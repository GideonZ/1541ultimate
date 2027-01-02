"""A stand-in for the device, for the stream suites' own test.

It answers the REST calls as `route_streams.cc`, `data_streamer.cc` and `routes.h`
read, sends packets in the formats of doc/stream_formats.md built with
`stream_encoder.py`, and runs on a clock of its own, so that a suite takes no
longer than its computations. `defects` names what it does wrong on purpose.
The addresses are documentation addresses, apart from the multicast groups the
firmware has as defaults.

It is as slow and as awkward as a device on a real network: a Wi-Fi start waits for
ARP while the old stream runs on, a stop takes a while, the video restart for a new
standard comes later, the first packet of a Wi-Fi stream is lost, the access point
holds Wi-Fi packets back now and then, a receiver socket hears what Linux would give
it, and the command interface is off.
"""

from __future__ import annotations

import contextlib
import functools
import json
import math
import random
import struct
import time
import threading
import zlib
from array import array
from dataclasses import dataclass, field

import stream_bench as sb
import stream_encoder as se
import stream_receiver as sr
import wifi_stream as ws
from report import Failure

RECEIVER = "192.0.2.10"
RECEIVER_NAME = "sim-receiver"
DEVICE_WIRED, DEVICE_WIFI = "192.0.2.20", "192.0.2.21"
REQUEST_STEP_S = 0.02
# vTaskDelay(20) at 200 Hz before the first look into the ARP table (data_streamer.cc): 0.1 s at least,
# and ten tries for a host that is slow to answer or does not exist.
ARP_S, ARP_SLOW_S = 0.1, 1.0
ARP_SLOW_EVERY = 7
STOP_S, STOP_SLOW_S = 0.1, 0.5      # most stops are far below the second that the OpenAPI text of stop_wifi allows
STANDARD_RESTART_S = 0.3            # the Wi-Fi task acts after the setting is stored
PAUSE_EVERY_S, PAUSE_S = 5.8, 0.1   # the access point of the test bench
REPEAT_EVERY_S = 8.2                # and it delivers a packet of each connection twice
UCI = (ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE)
HEAP = 2_000_000
RING = 4 * 65536 + 65536
NOISE_PAIRS = 1024 * 384
_random = random.Random(5)
NOISE = array("h", (_random.randint(-3000, 3000) for _ in range(NOISE_PAIRS)))
MENU_DEST = {("video", "ethernet"): "Stream VIC to", ("audio", "ethernet"): "Stream Audio to",
             ("debug", "ethernet"): "Stream Debug to", ("video", "wifi"): "WiFi Stream VIC to",
             ("audio", "wifi"): "WiFi Stream Audio to"}
BUS_MODES = ("6510 Only", "VIC Only", "6510 & VIC")

SETTINGS = {
    ws.SYSTEM_MODE: "PAL",
    ("Data Streams", "Stream VIC to"): "239.0.1.64:11000",
    ("Data Streams", "Stream Audio to"): "239.0.1.65:11001",
    ("Data Streams", "Stream Debug to"): "239.0.1.66:11002",
    ("Data Streams", "Debug Stream Mode"): BUS_MODES[0],
    ("Data Streams", "WiFi Stream VIC to"): "",
    ("Data Streams", "WiFi Stream Audio to"): "",
    ("Data Streams", "WiFi Audio Channels"): "Auto",
    ("Data Streams", "WiFi Audio Sample Rate"): "48 kHz",
}

WIFI_PARAMS = ("ip", "palette", "channel_mode", "frame_interval", "sample_rate")


DEFAULT_COLOURS = tuple((i * 16, i * 8, 255 - i * 16) for i in range(16))


def url_decode(text: str) -> str:
    out, at = [], 0
    while at < len(text):
        c = text[at]
        if c == "%" and len(text) > at + 2 and all(x in "0123456789abcdefABCDEF" for x in text[at + 1:at + 3]):
            out.append(chr(int(text[at + 1:at + 3], 16)))
            at += 3
            continue
        out.append(" " if c == "+" else c)
        at += 1
    return "".join(out).split("\0")[0]


@functools.lru_cache(maxsize=64)
def picture(lines: int, kind: str, colour: int) -> bytes:
    """Colour numbers: "bars" with the shift `colour`, "solid" of that colour, or "basic" with that border."""
    if kind == "solid":
        return bytes((colour,)) * (lines * sr.PIXELS_PER_LINE)
    top = (lines - 200) // 2
    if kind == "basic":
        edge = bytes((colour,)) * sr.PIXELS_PER_LINE
        row = bytes((colour,)) * 32 + bytes((6,)) * 320 + bytes((colour,)) * 32
        return edge * top + row * 200 + edge * (lines - 200 - top)
    border = bytes(sr.PIXELS_PER_LINE)
    row = bytes(32) + b"".join(bytes(((c + colour) & 15,)) * 8 for c in range(40)) + bytes(32)
    return border * top + row * 200 + border * (lines - 200 - top)


@functools.lru_cache(maxsize=64)
def packed(lines: int, kind: str, colour: int) -> bytes:
    return sr.pack_indices(picture(lines, kind, colour))


@functools.lru_cache(maxsize=64)
def coded(lines: int, kind: str, colour: int) -> bytes:
    return se.encode_picture(picture(lines, kind, colour) + bytes((272 - lines) * 384))


def png(lines: int, pixels: bytes, palette: bytes) -> bytes:
    def chunk(name: bytes, body: bytes) -> bytes:
        return struct.pack(">I", len(body)) + name + body + struct.pack(">I", zlib.crc32(name + body))

    swapped = pixels.translate(bytes(((v & 15) << 4 | v >> 4) for v in range(256)))
    raw = b"".join(b"\0" + swapped[at:at + 192] for at in range(0, len(swapped), 192))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 384, lines, 4, 3, 0, 0, 0))
            + chunk(b"PLTE", palette) + chunk(b"IDAT", zlib.compress(raw, 1)) + chunk(b"IEND", b""))


_blocks: dict = {}


def noise_pairs(start: int, count: int, centred: bool, gain: int) -> list[tuple[int, int]]:
    out = []
    for i in range(start, start + count):
        left = NOISE[i % NOISE_PAIRS] * gain // 4
        out.append((left, left if centred else NOISE[(i + 5000) % NOISE_PAIRS] * gain // 4))
    return out


@dataclass
class Stream:
    stream: str
    interface: str
    ip: str
    options: dict
    origin: str
    number: int = 0
    next_at: float = 0.0
    position: int = 0          # first pair of the next sound packet
    until: float = 0.0         # time limit, 0 without one
    palette_at: float = 0.0
    bus_mode: str = ""
    lose: int = 0              # packets still to be lost, from the start
    palette_wanted: bool = False

    @property
    def key(self) -> tuple[str, str]:
        return self.stream, self.interface

    @property
    def interval(self) -> int:
        return int(self.options.get("frame_interval") or 1)

    @property
    def half(self) -> bool:
        return str(self.options.get("sample_rate", "48000")) == "24000"

    @property
    def mode(self) -> str:
        return self.options.get("channel_mode") or "auto"


@dataclass
class SimBench(sb.Bench):
    defects: set = field(default_factory=set)
    wifi: bool = True
    shots: bool = True
    mask: str | None = "255.255.255.0"

    def netmask(self, address: str) -> str | None:
        return self.mask

    def __post_init__(self) -> None:
        self.receiver = RECEIVER
        self.name_of_receiver = RECEIVER_NAME
        self.lock = threading.RLock()
        self.time = 100.0
        self.streams: dict[tuple[str, str], Stream] = {}
        self.sinks: dict[str, sb.Sink] = {}
        self.next_port = 30000
        self.wifi_starts = self.wifi_stops = 0
        self.repeat_at: dict[str, float] = {}  # by destination: when the network delivers a packet twice next
        self.held: list = []                   # (release time, stream, datagram)
        self.burst_at = 0.0
        self.transferring = False
        self.in_flight = 0                     # screenshots being asked for at once
        self.settings_read: set = set()
        self.restart_at = 0.0                  # the video restart for a new standard that is still to come
        self.ram = dict(SETTINGS)
        self.ram[UCI] = "Disabled"             # the default (c64.cc)
        for key, value in ws_centred().items():
            self.ram[key] = value
        for key, value in EXTRA_SETTINGS.items():
            self.ram.setdefault(key, value)
        self.flash = dict(self.ram)
        self.flash_writes = 0
        self.shift, self.display = 0, "basic"
        self.previous_shift = 0
        self.flip = False
        self.leak = 0
        self.palette_generation = 1
        self.colours = list(DEFAULT_COLOURS)
        self.menu_shown = False
        self.sid_on = False
        self.gain = 4
        self.border = 14
        self.clock_frames = (0.0, 0.0)         # (time, frame position) since the last rate change
        self.clock_pairs = (0.0, 0.0)          # (time, pair position) since the last rate change
        self.setups = [(0, (True, 0))]         # (pair position, (centred, gain))
        self.counter = 0

    def has(self, defect: str) -> bool:
        return defect in self.defects

    # -- clock and packets --

    def now(self) -> float:
        return self.time

    def sleep(self, seconds: float) -> None:
        sb.stop_point()
        with self.lock:
            self.advance(seconds)

    @property
    def standard(self) -> str:
        return self.ram[ws.SYSTEM_MODE]

    @property
    def lines(self) -> int:
        return sb.MODE_LINES[self.standard]

    @property
    def fps(self) -> float:
        return sb.MODE_FPS[self.standard]

    @property
    def audio_rate(self) -> float:
        return ws.AUDIO_RATE_FULL[sb.MODE_FAMILY[self.standard]]

    def frame_at(self, when: float) -> float:
        at, position = self.clock_frames
        return position + (when - at) * self.fps

    def pair_at(self, when: float) -> float:
        at, position = self.clock_pairs
        return position + (when - at) * self.audio_rate

    def time_of(self, position: float) -> float:
        at, base = self.clock_pairs
        return at + (position - base) / self.audio_rate

    def setup_at(self, position: int) -> tuple[bool, int]:
        for start, setup in reversed(self.setups):
            if position >= start:
                return setup
        return self.setups[0][1]

    def advance(self, seconds: float) -> None:
        end = self.time + seconds
        while True:
            events = [(s.next_at, 0, s) for s in self.streams.values()]
            events += [(s.palette_at, 1, s) for s in self.streams.values() if s.palette_wanted]
            events += [(self.held[0][0], 2, None)] if self.held else []
            events += [(self.restart_at, 3, None)] if self.restart_at else []
            due = [e for e in events if e[0] <= end]
            if not due:
                break
            when, kind, stream = min(due, key=lambda e: (e[0], e[1]))
            self.time = max(self.time, when)
            if kind == 0:
                if stream.until and stream.next_at >= stream.until and not self.has("limit_ignored"):
                    del self.streams[stream.key]
                    if self.has("limit_ends_wifi"):
                        self.streams.pop((stream.stream, "wifi"), None)
                    continue
                self.emit(stream)
            elif kind == 1:
                self.emit_palette(stream)
            elif kind == 2:
                _, held, data = self.held.pop(0)
                self.hand_over(held, data)
            else:
                self.restart_video()
        self.time = end

    def deliver(self, stream: Stream, data: bytes) -> None:
        if stream.interface == "wifi" and self.has("wifi_silent"):
            return
        if stream.lose:
            stream.lose -= 1
            return
        into_pause = self.time % PAUSE_EVERY_S
        if stream.interface == "wifi" and into_pause < PAUSE_S:
            self.held.append((self.time - into_pause + PAUSE_S, stream, data))
            return
        self.hand_over(stream, data)

    def hand_over(self, stream: Stream, data: bytes) -> None:
        """As Linux does it: a multicast datagram to each socket on the port that takes it, a unicast one to
        the socket that was bound last among those on any address."""
        host, port = stream.ip.rsplit(":", 1)
        group = 224 <= int(host.split(".")[0]) < 240
        sinks = [s for s in self.sinks.values() if s.port == int(port)]
        if group:
            takers = [s for s in sinks if s.bind in (host, "") and (s.joined == host or s.multicast_all)]
        else:
            takers = [s for s in sinks if s.bind == ""][-1:] if host == RECEIVER else []
        times = [0.0]
        if stream.interface == "wifi" and not sr.is_palette_datagram(data):
            if self.time >= self.repeat_at.get(stream.ip, 0.0) or (self.has("sends_twice") and data[0] % 16 == 9):
                times += [0.0001]
                self.repeat_at[stream.ip] = self.time + REPEAT_EVERY_S
            elif self.has("number_twice") and data[0] % 64 == 9:
                times += [0.0001]
        for sink in takers:
            for later in times:
                if later and self.has("number_twice"):
                    data = data[:-1] + bytes([data[-1] ^ 1])
                sink.feed(data, self.time + later, f"{DEVICE_WIFI if stream.interface == 'wifi' else DEVICE_WIRED}:53248")

    def emit_palette(self, stream: Stream) -> None:
        """From a task of its own, once a second and after a change."""
        colours = self.colours
        if self.has("palette_not_on_ethernet") and stream.interface == "ethernet":
            colours = DEFAULT_COLOURS
        rgb = bytes(v for c in colours for v in c)
        stream.palette_at = self.time + 1.0
        self.deliver(stream, struct.pack("<HHH", self.palette_generation, 0, sr.PALETTE_LINE)
                     + sr.PALETTE_FORMAT + rgb)

    def emit(self, stream: Stream) -> None:
        if self.has("burst_loss") and stream.key == ("video", "ethernet") and self.burst_at and self.time > self.burst_at:
            self.burst_at = 0.0
            stream.number += 40             # less than a picture, once, well into a run
        if stream.stream == "video":
            self.emit_video(stream)
        elif stream.stream == "audio":
            self.emit_audio(stream)
        else:
            self.deliver(stream, struct.pack("<HH", stream.number & 0xFFFF, 0) + bytes(1440))
            stream.number += 1
            stream.next_at += 0.01

    def screen(self) -> tuple[str, int]:
        if self.display == "basic":
            return "basic", self.border
        if self.flip:
            return "solid", ws.FLIP_COLOURS[int(self.frame_at(self.time)) & 1]
        return "bars", self.shift

    def emit_video(self, stream: Stream) -> None:
        frame = int(self.frame_at(stream.next_at) + 0.5)
        at, position = self.clock_frames
        stream.next_at = at + (frame + 1 - position) / self.fps
        if frame % stream.interval:
            return
        lines = self.lines
        if self.has("lines_stay_272") and lines == 240 and stream.interface == "wifi":
            lines = 272
        kind, colour = self.screen()
        if stream.interface == "wifi":
            if self.has("wrong_pixel") and kind == "bars":
                kind, colour = "bars", (colour + 1) & 3
            packets = se.picture_packets(coded(lines, kind, colour), frame, stream.number, lines)
            for data in packets:
                self.deliver(stream, data)
            stream.number += len(packets)
            return
        pixels = packed(lines, kind, colour)
        for first in range(0, lines, 4):
            field_ = first | (0x8000 if first + 4 == lines else 0)
            self.deliver(stream, struct.pack("<HHHHBBH", stream.number & 0xFFFF, frame & 0xFFFF, field_, 384, 4, 4, 0)
                         + pixels[first * 192:(first + 4) * 192])
            stream.number += 1

    def emit_audio(self, stream: Stream) -> None:
        wifi = stream.interface == "wifi"
        size = 384 if wifi else 192
        position = stream.position
        stream.position += size
        stream.next_at = self.time_of(stream.position + size)
        centred, gain = self.setup_at(position)
        if not wifi:
            samples = [v for pair in noise_pairs(position, size, centred, gain) for v in pair]
            self.deliver(stream, struct.pack(f"<H{2 * size}h", stream.number & 0xFFFF, *samples))
            stream.number += 1
            return
        mode = stream.mode
        before = self.setup_at(position - 18) if stream.half else (centred, gain)
        key = (position % NOISE_PAIRS, mode, stream.half, centred, gain, before, self.has("auto_stays_mono"))
        if key not in _blocks:
            if stream.half:
                history = noise_pairs(position - 18, 18, *before)
                chunk = se.half_rate(history + noise_pairs(position, 384, centred, gain))[9:201]
            else:
                chunk = noise_pairs(position, 384, centred, gain)
            # auto looks at the samples it is about to send, after the half rate filter.
            same = all(left == right for left, right in chunk) or self.has("auto_stays_mono")
            sent_mode = "mono" if mode == "auto" and same else "stereo" if mode == "auto" else mode
            _blocks[key] = se.encode_block(chunk, sent_mode, block=0, half=stream.half)[0]
        lost = self.has("sound_loss") and stream.number % 16 == 9
        if self.has("wrong_sample") and stream.number % 16 == 9:
            chunk = noise_pairs(position, 384, centred, gain)
            chunk[100] = (chunk[100][0] + 50, chunk[100][1] + 50)
            if stream.half:
                chunk = chunk[::2]
            packets = se.encode_block(chunk, "stereo" if mode == "stereo" else "mono" if mode == "mono" or centred
                                      else "stereo", 4, 0, stream.half)[0]
        else:
            packets = _blocks[key]
        if not lost:
            for data in packets:
                self.deliver(stream, (stream.number & 0xFFFF).to_bytes(2, "little") + data[2:])
        stream.number += 1

    def begin(self, stream: str, interface: str, ip: str, options: dict, origin: str) -> None:
        if interface == "wifi":
            self.wifi_starts += 1
            self.advance(ARP_SLOW_S if self.wifi_starts % ARP_SLOW_EVERY == 0 else ARP_S)
        old = self.streams.get((stream, interface))
        new = Stream(stream, interface, ip, dict(options), origin)
        new.next_at = self.time + 0.01
        new.lose = 1 if interface == "wifi" else 0
        if (stream, interface) == ("video", "ethernet") and not self.burst_at:
            self.burst_at = self.time + 2.5
        wants_palette = options.get("palette") in ("1", 1)
        if stream == "video" and ((wants_palette and not self.has("palette_never")) or self.has("palette_always")):
            new.palette_wanted, new.palette_at = True, self.time + 0.01
        if old and interface == "ethernet":
            new.number = old.number     # the enable bit stays set, so nothing resets the counter
        if old and self.has("limit_inherited"):
            new.until = old.until
        if interface == "ethernet" and stream in ("video", "debug") and not self.has("debug_beside_video"):
            self.streams.pop(("debug" if stream == "video" else "video", "ethernet"), None)
        if stream == "audio":
            size = 384 if interface == "wifi" else 192
            new.position = math.ceil(self.pair_at(self.time) / size) * size
            new.next_at = self.time_of(new.position + size)
        if stream == "debug":
            new.bus_mode = self.ram["Data Streams", "Debug Stream Mode"]
        if old and interface == "wifi":
            if self.has("restart_keeps_numbers"):
                new.number = old.number
            if self.has("retarget_ignored") and old.ip != ip:
                new.ip = old.ip
        if old and self.has("new_options_ignored"):
            new.options = old.options
        if old and self.has("ring_leaks") and (stream, interface) == ("video", "wifi"):
            self.leak += 320 * 1024
        self.streams[stream, interface] = new

    # -- REST --

    def answer(self, code: int, *errors: str, **body: object) -> tuple[int, dict, bytes]:
        return code, {}, json.dumps({**body, "errors": list(errors)}).encode()

    def request(self, method: str, path: str, params: dict | None = None,
                timeout: float = sb.REQUEST_S) -> tuple[int, dict, bytes]:
        sb.stop_point()
        with self.lock:
            self.advance(REQUEST_STEP_S)
            path, _, query = path.partition("?")
            args: dict[str, str] = {}
            for token in query.split("&") if query else []:
                name, _, value = token.partition("=")
                args[url_decode(name)] = url_decode(value)
            args.update({k: str(v) for k, v in (params or {}).items()})
            if path == "/v1/streams":
                return self.answer(200, streams=self.listing())
            if path.startswith("/v1/streams/"):
                name, _, command = path.removeprefix("/v1/streams/").partition(":")
                return self.stream_call(url_decode(name), command, args)
            if path == sb.SCREENSHOT:
                return self.take_screenshot(args)
            if path == "/v1/machine:heap":
                return self.answer(200, free=HEAP - self.leak - (RING if ("video", "wifi") in self.streams else 0))
            if path == "/v1/version":
                return self.answer(200, version="0.1")
            if path.startswith("/v1/machine:"):
                command = path.removeprefix("/v1/machine:")
                if command == "menu_button":
                    self.menu_shown = not self.menu_shown
                if command == "reset":
                    self.reset()
                return self.answer(200)
            return self.answer(404, "unknown")

    def listing(self) -> list[dict]:
        entries = []
        for key in sb.LIST_ORDER:
            s = self.streams.get(key)
            if not s:
                continue
            running = sb.Running(s.stream, s.interface, s.ip, tuple(s.options.items()))
            entry = running.entry()
            entry["source_ip"] = DEVICE_WIFI if s.interface == "wifi" else DEVICE_WIRED
            entry["stops_in_ms"] = max(1, int((s.until - self.time) * 1000)) if s.until else 0
            if s.stream == "debug":
                entry["bus_mode"] = s.bus_mode
            entries.append(entry)
        if self.has("list_extra") and len(entries) >= 2:
            extra = dict(entries[0])
            extra["interface"] = "wifi" if extra["interface"] == "ethernet" else "ethernet"
            if extra["interface"] not in [e["interface"] for e in entries if e["stream"] == extra["stream"]]:
                entries.insert(1, extra)
        if self.has("list_old_options"):
            for entry in entries:
                if "channel_mode" in entry and entry["interface"] == "wifi":
                    entry["channel_mode"] = "auto"
        return entries

    def stream_call(self, stream: str, command: str, args: dict) -> tuple[int, dict, bytes]:
        allowed = {"start": ("ip", "palette"), "start_wifi": WIFI_PARAMS, "stop": (), "stop_wifi": ()}.get(command)
        if allowed is None:
            return self.answer(404, "unknown")
        errors = [f"Function {command} does not have parameter {k}" for k in args if k not in allowed]
        if command.startswith("start") and "ip" not in args:
            errors.append(f"Function {command} requires parameter ip")
        if errors and not (self.has("unknown_option_accepted") and "ip" in args):
            return self.answer(400, *errors)
        if stream.lower() not in ("video", "audio", "debug"):
            return self.answer(404, f"Unrecognized stream name '{stream}'")
        stream = stream.lower()
        wifi = command.endswith("_wifi")
        interface = "wifi" if wifi else "ethernet"
        if command == "start_wifi" and self.has("wifi_start_busy"):
            return self.answer(503, "The WiFi stream hardware has not released its buffer yet")
        if command == "stop_wifi" and stream == "video" and self.has("stop_video_fails"):
            raise Failure("video:stop_wifi: connection reset")
        if command.startswith("stop"):
            if wifi and stream == "debug":
                return self.answer(400, "The debug stream is sent over Ethernet only")
            self.stop_stream(stream, interface)
            return self.answer(200)
        error = self.option_error(stream, wifi, args)
        if error:
            if self.has("invalid_stops_stream"):
                self.streams.pop((stream, interface), None)
            if not (self.has("invalid_accepted") and "frame_interval" in args):
                return self.answer(400, "Bad option" if self.has("wrong_error_text") else error)
            args = {k: v for k, v in args.items() if k != "frame_interval"}
        if wifi and not self.wifi:
            return self.answer(501, "The FPGA has no WiFi stream block")
        if stream == "video" and not wifi and self.has("failed_start_ends_debug"):
            self.streams.pop(("debug", "ethernet"), None)
        ip = args["ip"]
        if not wifi and not ip and self.has("empty_ip_starts"):
            ip = self.ram["Data Streams", MENU_DEST[stream, interface]]
        status, resolved = self.resolve(stream, ip, wifi)
        if status:
            return self.answer(status, resolved)
        options = {k: v for k, v in args.items() if k != "ip"}
        for name in ("palette", "frame_interval", "sample_rate"):
            if name in options:
                options[name] = int(options[name])
        if self.has("rest_uses_settings") and wifi and stream == "audio" and "channel_mode" not in options:
            options["channel_mode"] = self.ram["Data Streams", "WiFi Audio Channels"].lower()
        if self.has("default_rate_24") and wifi and stream == "audio":
            options.setdefault("sample_rate", 24000)
        if self.has("start_restarts_other"):
            for other in list(self.streams.values()):
                if other.interface == "wifi" and other.key != (stream, interface):
                    other.number = 0
        if self.has("option_changes_other") and wifi and options.get("channel_mode") == "mono":
            video = self.streams.get(("video", "wifi"))
            if video:
                video.options.pop("frame_interval", None)
        if self.has("rest_saves_destination"):
            self.ram["Data Streams", MENU_DEST[stream, interface]] = resolved
        self.begin(stream, interface, resolved, options, "rest")
        if self.has("interval_ignored") and ("video", "wifi") in self.streams:
            self.streams["video", "wifi"].options.pop("frame_interval", None)
        return self.answer(200)

    def stop_stream(self, stream: str, interface: str) -> None:
        if interface == "wifi" and (stream, interface) in self.streams:
            self.wifi_stops += 1
            self.advance(STOP_SLOW_S if self.wifi_stops % 4 == 0 else STOP_S)
        if self.has("stop_is_ignored") and (stream, interface) in self.streams and interface == "wifi":
            gone = self.streams[stream, interface]
            gone.stream, gone.interface = "ghost_" + stream, interface
            self.streams[gone.stream, interface] = self.streams.pop((stream, interface))
            gone.stream = stream
            return
        removed = self.streams.pop((stream, interface), None)
        if removed and self.has("ring_leaks") and (stream, interface) == ("video", "wifi"):
            self.leak += 320 * 1024
        if removed and self.has("stop_ends_other") and interface == "wifi":
            self.streams.pop(("audio" if stream == "video" else "video", "wifi"), None)

    def option_error(self, stream: str, wifi: bool, args: dict) -> str | None:
        if wifi and stream == "debug":
            return "The debug stream is sent over Ethernet only"
        palette = args.get("palette")
        if palette is not None and (stream != "video" or palette not in ("0", "1")):
            return "Palette must be 0 or 1 and is only valid for the video stream"
        video = stream == "video"
        channel = args.get("channel_mode")
        if channel is not None:
            if video:
                return "Channel_mode is only valid for the audio stream"
            if channel not in ("auto", "stereo", "mono"):
                return "Channel_mode must be auto, stereo or mono"
        interval = args.get("frame_interval")
        if interval is not None:
            if not video:
                return "Frame_interval is only valid for the video stream"
            if not interval or any(c not in "0123456789" for c in interval) or not 1 <= int(interval) <= 255:
                return "Frame_interval must be a whole number from 1 to 255"
        rate = args.get("sample_rate")
        if rate is not None:
            if video:
                return "Sample_rate is only valid for the audio stream"
            if rate not in ("24000", "48000"):
                return "Sample_rate must be 24000 or 48000"
        return None

    def resolve(self, stream: str, ip: str, wifi: bool) -> tuple[int, str]:
        host, colon, port_text = ip.partition(":")
        if not host or len(ip) > 36:
            return 400, "Invalid Parameter"
        if host == RECEIVER_NAME:
            host = RECEIVER
        parts = host.split(".")
        if len(parts) != 4 or not all(p.isdigit() and int(p) < 256 for p in parts):
            self.advance(ARP_SLOW_S)
            return 404, "Network Host Resolve Error"
        port = sb.DEFAULT_PORT[stream] if not colon else int(port_text) if port_text.isdigit() else 0
        if not 1 <= port <= 65535 and not self.has("port_unchecked"):
            return 400, "Invalid Parameter"
        first = int(parts[0])
        if wifi and (224 <= first < 240 or host in ("255.255.255.255", "192.0.2.255", "0.0.0.0")):
            return 400, "A WiFi stream needs a single host, not a multicast group or broadcast"
        group = 224 <= first < 240 or host == "255.255.255.255"
        if not group and host not in (RECEIVER, "0.0.0.0") and host.startswith("192.0.2."):
            return 404, "Network Host Resolve Error"
        return 0, f"{host}:{port}"

    # -- screenshots --

    def screenshot(self, raw: bool, timeout: float = sb.REQUEST_S) -> tuple[int, bytes]:
        if not self.has("shot_503_contended"):
            return super().screenshot(raw, timeout)
        self.in_flight += 1
        try:
            time.sleep(0.002)       # real time, so that the clients overlap
            if self.in_flight > 1:
                return 503, b'{"errors":["The screenshot did not complete in time"]}'
            return super().screenshot(raw, timeout)
        finally:
            self.in_flight -= 1

    @contextlib.contextmanager
    def transfer(self):
        self.transferring = True
        try:
            yield
        finally:
            self.transferring = False

    def take_screenshot(self, args: dict) -> tuple[int, dict, bytes]:
        form = args.get("format", "png")
        if form not in ("png", "raw"):
            return self.answer(400, "Format must be png or raw")
        if not self.shots:
            return self.answer(501, "The FPGA has no WiFi stream block")
        self.counter += 1
        lines = self.lines
        kind, colour = self.screen()
        if self.has("old_screenshot") and kind == "bars" and self.counter % 3 == 0:
            colour = self.previous_shift
        pixels = packed(lines, kind, colour)
        busy = len(self.streams)
        if self.has("torn_screenshot") and self.counter % 7 == 3:
            other = packed(lines, "bars", (colour + 1) & 3)
            pixels = pixels[:len(pixels) // 2] + other[len(pixels) // 2:]
        if self.has("shot_503") and self.counter % 5 == 0:
            return self.answer(503, sb.SHOT_503[2])
        if self.has("shot_500_under_load") and busy >= 2 and self.counter % 9 == 0:
            return self.answer(500, "Out of memory")
        if self.has("shot_freezes_stream") and busy:
            for stream in self.streams.values():
                stream.next_at = max(stream.next_at, self.time + 0.5)
        if self.has("shot_waits_for_transfer") and self.transferring:
            self.advance(20.0)
        if self.has("shot_starts_stream") and ("video", "wifi") not in self.streams and self.counter % 4 == 0:
            self.begin("video", "wifi", f"{RECEIVER}:1", {}, "rest")
        if self.has("shot_leaks"):
            self.leak += 4096
        if self.has("stop_fails") and len(self.streams) == 4:
            self.defects.add("stop_video_fails")
            return self.answer(500, "Out of memory")
        if form == "raw":
            return 200, {}, pixels
        return 200, {}, png(lines, pixels, bytes(v for c in self.colours for v in c))

    # -- settings and machine --

    def config_get(self, category: str, item: str) -> str | None:
        sb.stop_point()
        with self.lock:
            if self.has("setting_read_fails") and item == "Vol Drive 1" and item not in self.settings_read:
                self.settings_read.add(item)
                raise Failure(f"{category} / {item} could not be read: HTTP 503")
            self.advance(REQUEST_STEP_S)
            return self.ram.get((category, item))

    def config_set(self, category: str, item: str, value: str) -> None:
        sb.stop_point()
        with self.lock:
            self.advance(REQUEST_STEP_S)
            old = self.ram.get((category, item))
            if (category, item) == ws.SYSTEM_MODE and value != old:
                self.change_standard(value)
            self.ram[category, item] = value
            if category in ("Audio Mixer", "SID Addressing", "UltiSID Configuration") and value != old:
                self.change_sound(item)

    def config_choices(self, category: str, item: str) -> list[str]:
        return CHOICES.get((category, item), [])

    def change_standard(self, value: str) -> None:
        position = self.pair_at(self.time)
        self.clock_frames = (self.time, self.frame_at(self.time))
        self.ram[ws.SYSTEM_MODE] = value
        self.clock_pairs = (self.time, position)
        if self.has("rate_stays"):      # Wi-Fi sound comes back at the full rate
            for stream in self.streams.values():
                if stream.key == ("audio", "wifi"):
                    stream.options.pop("sample_rate", None)
        if ("video", "wifi") in self.streams:
            self.restart_at = self.time + STANDARD_RESTART_S
        if self.has("standard_restarts_ethernet"):
            for stream in self.streams.values():
                if stream.interface == "ethernet":
                    stream.number = 0
        for stream in self.streams.values():
            stream.next_at = self.time + 0.01
            if stream.stream == "audio":
                stream.next_at = self.time_of(stream.position + (384 if stream.interface == "wifi" else 192))

    def restart_video(self) -> None:
        self.restart_at = 0.0
        video = self.streams.get(("video", "wifi"))
        if not video:
            return
        video.number, video.lose = 0, 1
        if self.has("standard_loses_options"):
            video.options = {}
            video.palette_wanted = False
        if self.has("standard_stops_stream"):
            del self.streams["video", "wifi"]

    def change_sound(self, item: str) -> None:
        panned = self.ram.get(("Audio Mixer", "Pan UltiSID 1")) != "Center"
        second = self.ram.get(("Audio Mixer", "Vol UltiSid 2")) != "OFF"
        silent = (self.ram.get(("Audio Mixer", "Vol UltiSid 1")) == "OFF"
                  or self.ram.get(("SID Addressing", "UltiSID 1 Address")) == "Unmapped")
        gain = 0 if silent else 2 if self.ram.get(("Audio Mixer", "Vol UltiSid 1")) != " 0 dB" else 4
        self.gain = gain
        self.mixed(not (panned or second))
        if self.has("mixer_change_gap"):
            for stream in self.streams.values():
                if stream.stream == "audio":
                    stream.number += 40

    def mixed(self, centred: bool | None = None) -> None:
        """The sound from the next block on."""
        centred = self.setups[-1][1][0] if centred is None else centred
        at = (int(self.pair_at(self.time)) // 384 + 2) * 384
        self.setups.append((at, (centred, self.gain if self.sid_on else 0)))

    def fixture(self) -> None:
        with self.lock:
            self.advance(0.3)
            self.display, self.flip, self.sid_on, self.shift = "bars", False, True, 0
            self.mixed()

    def reset(self) -> None:
        self.display, self.flip, self.sid_on, self.border = "basic", False, False, 14
        self.mixed()
        if self.has("reset_stops_stream"):
            self.streams.pop(("video", "wifi"), None)

    def write(self, address: int, data: bytes) -> None:
        sb.stop_point()
        with self.lock:
            self.advance(REQUEST_STEP_S)
            if address == 0xD020:
                self.border = data[0] & 15
            elif address == 0xD800:
                self.previous_shift, self.shift = self.shift, data[0] & 15
            elif address == ws.MODE_ADDRESS:
                self.flip = data[0] == ws.MODE_FLIP
            elif address == 0xD418:
                self.sid_on = True
                self.mixed()

    def run_program(self, kind: str) -> None:
        with self.lock:
            self.advance(0.3)
            if kind == "prg":
                self.display, self.shift = "bars", 0
            self.sid_on = True
            self.mixed()

    def control_command(self) -> None:
        sb.stop_point()
        self.advance(REQUEST_STEP_S)
        if self.has("no_command_interface"):
            raise sb.Unsupported("the command interface does not answer")
        if self.ram[UCI] != "Enabled":      # an Ultimate 64 answers at the registers and stays busy
            raise Failure("the command interface is not idle: status $FF")

    def get_palette(self) -> bytes:
        with self.lock:
            self.control_command()
            return bytes(v for c in self.colours for v in c)

    def set_palette_colour(self, index: int, rgb: tuple[int, int, int]) -> None:
        with self.lock:
            self.control_command()
            self.colours[index] = tuple(rgb)
            self.new_palette()

    def set_palette(self, rgb: bytes) -> None:
        with self.lock:
            self.control_command()
            self.colours = [tuple(rgb[i:i + 3]) for i in range(0, 48, 3)]
            self.new_palette()

    def new_palette(self) -> None:
        self.palette_generation += 1
        for stream in self.streams.values():
            stream.palette_at = self.time + 0.01

    # -- sinks, menu, DMA, hostile clients --

    def sink(self, interface: str, port: int = 0) -> sb.Sink:
        if not port:
            self.next_port += 1
            port = self.next_port
        host = RECEIVER if interface == "wifi" else self.wired_group
        sink = sb.Sink(f"{host}:{port}", interface)
        sink.bind, sink.multicast_all = sb.socket_plan(interface, self.wired_group)
        sink.joined = None if interface == "wifi" else self.wired_group
        self.sinks[sink.address] = sink
        return sink

    def menu(self, stream: str, interface: str, start: bool, cancel: bool = False) -> None:
        with self.lock:
            self.advance(0.5)
            running = (stream, interface) in self.streams
            if self.has("menu_shows_no_stop") and running and self.streams[stream, interface].origin == "rest":
                running = False
            if running == start:
                raise Failure(f"the menu does not offer to {'start' if start else 'stop'} the {stream} stream")
            if not start:
                self.stop_stream(stream, interface)
                if self.has("menu_stop_ends_other_interface"):
                    self.streams.pop((stream, "wifi" if interface == "ethernet" else "ethernet"), None)
                return
            if cancel and not self.has("cancel_starts"):
                return
            destination = self.ram["Data Streams", MENU_DEST[stream, interface]]
            self.flash_writes += 1          # written as soon as the box is confirmed, before the name is resolved
            self.flash.update({k: v for k, v in self.ram.items() if k[0] == "Data Streams"})
            status, resolved = self.resolve(stream, destination, interface == "wifi")
            if status:
                raise Failure(f"popup: {resolved}")
            options: dict = {}
            if (stream, interface) == ("audio", "wifi") and not self.has("menu_ignores_settings"):
                channel = self.ram["Data Streams", "WiFi Audio Channels"].lower()
                half = self.ram["Data Streams", "WiFi Audio Sample Rate"] == "24 kHz"
                if channel != "auto":
                    options["channel_mode"] = channel
                if half:
                    options["sample_rate"] = 24000
            self.begin(stream, interface, resolved, options, "menu")

    def menu_offers(self, transport: str = "overlay") -> dict[tuple[str, str], str]:
        with self.lock:
            self.advance(0.3)
            return {key: "stop" if key in self.streams else "start" for key in sb.FOUR}

    @contextlib.contextmanager
    def saved_settings(self):
        ram = {k: v for k, v in self.ram.items() if k[0] == "Data Streams"}
        flash = {k: v for k, v in self.flash.items() if k[0] == "Data Streams"}
        try:
            yield
        finally:
            self.flash.update(flash)
            self.ram.update(ram)

    def dma(self, stream: str, start: bool, destination: str = "", ticks: int = 0) -> None:
        sb.stop_point()
        with self.lock:
            self.advance(REQUEST_STEP_S)
            if self.has("dma_stops_wifi"):
                self.streams.pop((stream, "wifi"), None)
            if not start:
                self.streams.pop((stream, "ethernet"), None)
                return
            destination = destination or self.ram["Data Streams", MENU_DEST[stream, "ethernet"]]
            status, resolved = self.resolve(stream, destination, False)
            if not status:
                other = ("debug" if stream == "video" else "video", "ethernet")
                if self.has("video_debug_race") and stream == "debug" and other in self.streams:
                    del self.streams[other]     # each start switches the other off, and neither runs
                    return
                self.begin(stream, "ethernet", resolved, {}, "dma")
                if ticks:
                    self.streams[stream, "ethernet"].until = self.time + ticks / 200

    def broken_screenshot(self, kind: str) -> None:
        with self.lock:
            self.advance(0.05)
            if self.has("broken_client_leaks"):
                self.leak += 16384
            if self.has("broken_client_wedges") and kind == "half":
                self.shots = False


def ws_centred() -> dict:
    mixer, addressing = "Audio Mixer", "SID Addressing"
    return {(mixer, "Vol UltiSid 1"): " 0 dB", (mixer, "Pan UltiSID 1"): "Center",
            (mixer, "Vol UltiSid 2"): "OFF", (mixer, "Vol Socket 1"): "OFF", (mixer, "Vol Socket 2"): "OFF",
            (mixer, "Vol Sampler L"): "OFF", (mixer, "Vol Sampler R"): "OFF", (mixer, "Vol Drive 1"): "OFF",
            (mixer, "Vol Drive 2"): "OFF", (mixer, "Vol Tape Read"): "OFF", (mixer, "Vol Tape Write"): "OFF",
            (addressing, "UltiSID 1 Address"): "$D400"}


_U64, _FILTER, _TURBO = "U64 Specific Settings", "UltiSID Configuration", "U64 Specific Settings"
EXTRA_SETTINGS: dict = {
    ("Audio Mixer", "Pan UltiSID 2"): "Center",
    ("SID Addressing", "UltiSID 2 Address"): "Unmapped",
    (_FILTER, "UltiSID 1 Filter Curve"): "8580 Lo",
    (_FILTER, "UltiSID 1 Filter Resonance"): "Low",
    (_FILTER, "UltiSID 1 Combined Waveforms"): "6581",
    (_FILTER, "UltiSID 1 Digis Level"): "Medium",
    (_U64, "SID Player Autoconfig"): "Enabled",
    (_U64, "HDMI Scan lines"): "Enabled",
    (_TURBO, "Turbo Control"): "Off",
    (_TURBO, "CPU Speed"): " 1",
}
CHOICES: dict = {
    ws.SYSTEM_MODE: list(sb.MODE_LINES),
    (_FILTER, "UltiSID 1 Filter Curve"): ["8580 Lo", "6581"],
    (_FILTER, "UltiSID 1 Filter Resonance"): ["Low", "High"],
    (_FILTER, "UltiSID 1 Combined Waveforms"): ["6581", "8580"],
    (_FILTER, "UltiSID 1 Digis Level"): ["Medium", "Max"],
    (_U64, "HDMI Scan lines"): ["Disabled", "Enabled"],
}
