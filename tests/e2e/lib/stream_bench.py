"""What the stream state, race, option, menu and live change suites share.

A `Bench` is the device as these suites use it. `DeviceBench` drives a real one;
`sim_device.SimBench` is the stand-in of `tests/lib/e2e_streams_sim_test.py`.
The suites talk to nothing else, so both run the same code.

A `Rig` holds a model of the streams that should run (which stream, over which
interface, with which options, started by whom, under which video standard and
sound setup). `Rig.check` compares the device with the model: the list, the
packets of every running stream, silence of the others, a screenshot, and the
Wi-Fi stream against the Ethernet stream.
"""

from __future__ import annotations

import contextlib
import functools
import ipaddress
import json
import socket
import sys
import threading
import time
import urllib.parse
from collections.abc import Callable
from dataclasses import dataclass, field

import assembler
import bootstrap
import profiles
import screenshot_decode as shot
import stream_compare as sc
import stream_receiver as sr
import uci as uci_lib
import wifi_load as wl
import wifi_stream as ws
from api import UltimateApi
from report import (Failure, check, check_skip, check_start, detail, format_exception,
                    teardown_step)
from wifi_stream import expect

ETHERNET, WIFI = "ethernet", "wifi"
VIDEO, AUDIO, DEBUG = "video", "audio", "debug"
# The four streams of the state suites, as (stream, interface).
FOUR = ((VIDEO, WIFI), (AUDIO, WIFI), (VIDEO, ETHERNET), (AUDIO, ETHERNET))
DEFAULT_PORT = {VIDEO: 11000, AUDIO: 11001, DEBUG: 11002}
NAMES = {(VIDEO, WIFI): "Wi-Fi video", (AUDIO, WIFI): "Wi-Fi sound", (VIDEO, ETHERNET): "Ethernet video",
         (AUDIO, ETHERNET): "Ethernet sound", (DEBUG, ETHERNET): "debug"}

SCREENSHOT = ws.SCREENSHOT_PATH
# The documented 503 answers of machine:screenshot (software/api/route_machine.cc).
SHOT_503 = ("The screenshot did not complete in time",
            "An earlier screenshot is still pending in the hardware",
            "Every attempt of the screenshot ended early")

# Video modes of "System Mode" (color_sel in u64_config.cc). Lines follow the cycles per line of
# color_timings.cc: 63 cycles is a 312 line frame, 65 a 262 line one. The mixed modes use nominal rates.
MODE_LINES = {"PAL": 272, "NTSC": 240, "PAL-60": 240, "NTSC-50": 272, "PAL-60/L": 240, "NTSC-50/L": 272}
MODE_FPS = {"PAL": 50.1245, "NTSC": 59.8261, "PAL-60": 60.0, "NTSC-50": 50.0, "PAL-60/L": 60.0, "NTSC-50/L": 50.0}
MODE_FAMILY = {name: ("PAL" if lines == 272 else "NTSC") for name, lines in MODE_LINES.items()}

# A stream that stopped has this long to run dry, then a silent window follows. Sound comes every 8 ms
# at most and video every 20 ms, so a stream that goes on shows many packets in the window.
DRAIN_S = 0.2
OVERLAP_S = 2.0         # an access point can hold packets back for more than a second
QUIET_S = 0.15
RESTART_S = 1.0                 # settling time for the Wi-Fi video restart and address resolution
FIRST_PACKET_S = 4.0            # allowance for startup before the time to receive the requested pictures
MAX_LOSS = 0.005                # DEFAULT_MAX_LOSS of wifi_stream_test.py
LOSS_FLOOR = 2                  # packets a short recording may lose on a radio link
REPEAT_S = 0.005                # a copy that the network made arrives this soon after the packet
REQUEST_S = 10.0
SHIFTS = 4                      # the colour shifts the test picture cycles through
BARS_ROWS = range(-40, 41, 8)


class Unsupported(ws.Unsupported):
    pass


# Set while the threads of `parallel` have to end: after an interrupt or a client that never finished.
STOPPING = threading.Event()


def stop_point() -> None:
    """Called by a bench before anything it does to the device."""
    if STOPPING.is_set() and threading.current_thread() is not threading.main_thread():
        raise Failure("the run is being stopped")


def socket_plan(interface: str, group: str) -> tuple[str, bool]:
    """(address to bind, IP_MULTICAST_ALL) of a receiver. Linux hands a multicast datagram to every
    socket on its port unless told otherwise, and a unicast one to only one of the sockets bound to any
    address, so the group's socket binds the group and no socket takes groups it did not join."""
    return ("" if interface == WIFI else group), False


class Receiver(sr.UdpReceiver):
    """A UdpReceiver on a socket made after `socket_plan`."""

    def __init__(self, sink, interface: str, port: int, group: str, name: str) -> None:
        super().__init__(sink, name=name)
        bind, multicast_all = socket_plan(interface, group)
        self._sock.close()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, self.BUFFER_BYTES)
        self._sock.setsockopt(socket.IPPROTO_IP, getattr(socket, "IP_MULTICAST_ALL", 49), int(multicast_all))
        self._sock.bind((bind if sr.is_multicast(bind or "0.0.0.0") else "", port))
        if interface == ETHERNET and sr.is_multicast(group):
            self._sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                                  socket.inet_aton(group) + socket.inet_aton("0.0.0.0"))
        self.stamp_arrivals()


# ------------------------------------------------------------------- picture --


def shift_of(indices: bytes, lines: int) -> int:
    """The colour shift k of a bars picture: column c has colour (c + k) & 15. Failure otherwise."""
    expect(len(indices) == lines * sr.PIXELS_PER_LINE, f"{len(indices)} pixels for {lines} lines")
    first = lines // 2 * sr.PIXELS_PER_LINE + ws.BARS_LEFT
    shift = indices[first] & 15
    wanted = b"".join(bytes([(c + shift) & 15]) * ws.BARS_CELL for c in range(ws.BARS_COLUMNS))
    for offset in BARS_ROWS:
        at = (lines // 2 + offset) * sr.PIXELS_PER_LINE
        row = indices[at:at + sr.PIXELS_PER_LINE]
        expect(row[4] == 0 and row[-5] == 0, f"line {lines // 2 + offset}: the border is not black")
        got = row[ws.BARS_LEFT:ws.BARS_LEFT + len(wanted)]
        expect(got == wanted, f"line {lines // 2 + offset}: not the bars with shift {shift}: a torn or wrong picture")
    return shift


def row_shifts(indices: bytes, lines: int) -> set[int]:
    """The shifts of the sampled rows, for a picture grabbed while the colours changed."""
    found = set()
    for offset in BARS_ROWS:
        row = indices[(lines // 2 + offset) * sr.PIXELS_PER_LINE:][:sr.PIXELS_PER_LINE]
        cells = {(row[ws.BARS_LEFT + c * ws.BARS_CELL] - c) & 15 for c in range(ws.BARS_COLUMNS)}
        found |= cells
    return found


def colour_ram(shift: int) -> bytes:
    return bytes((column + shift) & 15 for _ in range(25) for column in range(40))


@functools.lru_cache(maxsize=256)
def picture_of(code: bytes, lines: int) -> bytes:
    return sr.decode_picture(code, lines)[0]


@functools.lru_cache(maxsize=256)
def png_of(body: bytes) -> shot.Bitmap:
    return shot.parse_png(body)


def screenshot_picture(body: bytes, raw: bool) -> tuple[int, bytes]:
    """(lines, colour numbers) of a screenshot, or Failure."""
    if raw:
        return shot.parse_raw(body)
    bitmap = png_of(body)
    return bitmap.height, bitmap.indices


def frames_of(datagrams: list[bytes]) -> list[sr.Frame]:
    """The complete pictures of a recording, with the pixels of the coded ones decoded."""
    receiver = sr.VideoReceiver()
    frames: list[sr.Frame] = []
    receiver.on_frame = frames.append
    for data in datagrams:
        receiver.feed(data, 0.0)
    for frame in frames:
        if frame.coded:
            frame.pixels = picture_of(frame.code, frame.height)
    return frames


# --------------------------------------------------------------------- sinks --


class Sink:
    """A receiver that keeps every datagram with its time of arrival."""

    def __init__(self, address: str, interface: str) -> None:
        self.interface = interface
        self.address = address          # "ip:port", as the list reports it
        self.log: list[tuple[float, bytes]] = []
        self.senders: set[str] = set()
        self.repeated: list[float] = []  # arrival of copies that are not in the log, since the last check
        self.udp: sr.UdpReceiver | None = None

    def feed(self, data: bytes, now: float, sender: str | None = None) -> None:
        # A Wi-Fi network can deliver a packet twice, which a receiver ignores. Measured: one packet
        # in 8.2 s of each stream, on two devices, 0.02 to 0.2 ms apart and with the same bytes.
        if self.interface == WIFI and any(data == old and now - at < REPEAT_S for at, old in self.log[-4:]):
            self.repeated.append(now)
            return
        self.log.append((now, data))
        if sender:
            self.senders.add(sender)

    @property
    def port(self) -> int:
        return int(self.address.rsplit(":", 1)[1])

    def since(self, when: float) -> list[tuple[float, bytes]]:
        log = self.log
        at = len(log)
        while at and log[at - 1][0] > when:
            at -= 1
        return log[at:]

    def datagrams(self, when: float, until: float = float("inf")) -> list[bytes]:
        return [data for t, data in self.since(when) if t <= until]

    def media(self, when: float) -> list[bytes]:
        """Without the palette packets, which are numbered on their own."""
        return [data for data in self.datagrams(when) if not sr.is_palette_datagram(data)]


# ------------------------------------------------------------------- the bench --


class Bench:
    """What a suite needs of a device. A subclass provides the primitives."""

    receiver = "0.0.0.0"            # this host, as the device sees it
    wired_group = "239.0.1.64"
    name_of_receiver: str | None = None
    name_given = False              # by --receiver-name, so the device has to resolve it

    # -- time --
    def now(self) -> float:
        raise NotImplementedError

    def sleep(self, seconds: float) -> None:
        raise NotImplementedError

    def wait(self, condition: Callable[[], bool], timeout: float, what: str) -> None:
        deadline = self.now() + timeout
        while not condition():
            expect(self.now() < deadline, f"{what} did not happen within {timeout:.1f}s")
            self.sleep(0.02)

    # -- REST --
    def request(self, method: str, path: str, params: dict | None = None,
                timeout: float = REQUEST_S) -> tuple[int, dict, bytes]:
        """One attempt, no retry: a request that fails is an answer of the device."""
        raise NotImplementedError

    def listed(self) -> list[dict]:
        code, _, body = self.request("GET", "/v1/streams")
        expect(code == 200, f"GET /v1/streams answered HTTP {code}: {body[:160]!r}")
        return json.loads(body)["streams"]

    def call(self, stream: str, command: str, **params: object) -> tuple[int, str]:
        code, _, body = self.request("PUT", f"/v1/streams/{stream}:{command}", params=params or None,
                                     timeout=ws.STREAM_TIMEOUT_SECONDS)
        return code, body.decode("utf-8", "replace")

    def screenshot(self, raw: bool, timeout: float = REQUEST_S) -> tuple[int, bytes]:
        code, _, body = self.request("GET", SCREENSHOT, params={"format": "raw"} if raw else None, timeout=timeout)
        return code, body

    def heap(self) -> int | None:
        code, _, body = self.request("GET", "/v1/machine:heap")
        if code == 404:
            return None
        expect(code == 200, f"machine:heap answered HTTP {code}")
        return int(json.loads(body)["free"])

    def transfer(self) -> contextlib.AbstractContextManager:
        """Upload and download a file without a pause meanwhile."""
        raise NotImplementedError

    def version_answers(self) -> None:
        code, _, _ = self.request("GET", "/v1/version")
        expect(code == 200, f"GET /v1/version answered HTTP {code}")

    def netmask(self, address: str) -> str | None:
        """The netmask of the device's interface whose subnet holds `address`; None when the device reports none."""
        return None

    # -- settings and machine --
    def config_get(self, category: str, item: str) -> str | None:
        raise NotImplementedError

    def config_set(self, category: str, item: str, value: str) -> None:
        """In memory only; nothing is written to flash."""
        raise NotImplementedError

    def fixture(self) -> None:
        """Reset, run the picture program and start a noise that does not repeat on the SID."""
        raise NotImplementedError

    def config_choices(self, category: str, item: str) -> list[str]:
        """The values an enumerated setting can have."""
        raise NotImplementedError

    def write(self, address: int, data: bytes) -> None:
        raise NotImplementedError

    def reset(self) -> None:
        raise NotImplementedError

    def machine(self, command: str) -> None:
        """pause, resume or menu_button."""
        code, _, body = self.request("PUT", f"/v1/machine:{command}")
        expect(code == 200, f"machine:{command} answered HTTP {code}: {body[:120]!r}")

    def noise(self) -> None:
        ws.play_noise(self.write)

    def run_program(self, kind: str) -> None:
        """"prg" runs the picture program again, "sid" plays a tune."""
        raise NotImplementedError

    def get_palette(self) -> bytes:
        """The 48 bytes of the active palette, through the command interface."""
        raise NotImplementedError

    def set_palette_colour(self, index: int, rgb: tuple[int, int, int]) -> None:
        raise NotImplementedError

    def set_palette(self, rgb: bytes) -> None:
        raise NotImplementedError

    # -- sinks --
    def sink(self, interface: str, port: int = 0) -> Sink:
        raise NotImplementedError

    def close_sinks(self) -> None:
        pass

    # -- the menu, the DMA service and hostile clients --
    def menu(self, stream: str, interface: str, start: bool, cancel: bool = False) -> None:
        raise NotImplementedError

    def menu_offers(self, transport: str = "overlay") -> dict[tuple[str, str], str]:
        """What the Streams menu offers for each of the four streams: "start" or "stop"."""
        raise NotImplementedError

    def saved_settings(self):
        """A context manager that leaves the Data Streams store, RAM and flash, as it found it."""
        return contextlib.nullcontext()

    def dma(self, stream: str, start: bool, destination: str = "", ticks: int = 0) -> None:
        raise NotImplementedError

    def broken_screenshot(self, kind: str) -> None:
        """A screenshot request that the client abandons: "abort", "half" or "slow"."""
        raise NotImplementedError


class DeviceBench(Bench):
    def __init__(self, api: UltimateApi, receiver: str | None = None, receiver_name: str | None = None) -> None:
        self.api = api
        self.receiver = ws.receiver_address(api, receiver)
        self.wired_group = api.target.video_group
        self.name_given = receiver_name is not None
        self.name_of_receiver = receiver_name or socket.gethostname()
        self._sinks: list[Sink] = []

    def now(self) -> float:
        return time.monotonic()

    def sleep(self, seconds: float) -> None:
        stop_point()
        time.sleep(seconds)

    def request(self, method: str, path: str, params: dict | None = None,
                timeout: float = REQUEST_S) -> tuple[int, dict, bytes]:
        stop_point()
        return self.api.rest.request(method, path, params=params, timeout=timeout, retries=1)

    @contextlib.contextmanager
    def transfer(self):
        load = wl.FtpLoad(self.api.host, self.api.rest.password or None, REQUEST_S)
        load.start()
        try:
            yield
        finally:
            result = load.finish()
        expect(not result["errors"], f"the file transfer failed: {result['errors']}")
        expect(result["uploads"] > 0, "no file was transferred")

    def netmask(self, address: str) -> str | None:
        uci = uci_lib.Uci(self.api.machine)
        if not uci_lib.interface_present(uci):
            return None

        def ask(*command: int) -> bytes:
            answer = uci.transact(bytes([uci_lib.TARGET_NETWORK, *command]))
            expect(answer.status_text == ws.STATUS_OK, f"network command {command} answered {answer.status_text!r}")
            return answer.data

        host = int(ipaddress.IPv4Address(address))
        masks = set()
        for index in range(ask(0x02)[0]):               # GET_INTERFACE_COUNT
            data = ask(0x05, index)                     # GET_IPADDR: address, netmask, gateway
            own, mask = int.from_bytes(data[:4], "big"), int.from_bytes(data[4:8], "big")
            if mask and own & mask == host & mask:
                masks.add(mask)
        return str(ipaddress.IPv4Address(masks.pop())) if len(masks) == 1 else None

    def config_get(self, category: str, item: str) -> str | None:
        """None only when the device says that it has no such setting; anything else that goes wrong raises."""
        path = f"/v1/configs/{urllib.parse.quote(category, safe='')}/{urllib.parse.quote(item, safe='')}"
        code, _, body = self.api.rest.request("GET", path)
        if code == 404:
            return None
        expect(code == 200, f"{category} / {item} could not be read: HTTP {code}")
        entry = json.loads(body).get(category, {}).get(item)
        if entry is None:       # a name no item matches gives an empty category
            return None
        current = entry.get("current") if isinstance(entry, dict) else entry
        expect(current is not None, f"{category} / {item}: the device reports no current value")
        return str(current)

    def config_set(self, category: str, item: str, value: str) -> None:
        stop_point()
        self.api.configs.set(category, item, value)

    def config_choices(self, category: str, item: str) -> list[str]:
        return [str(v) for v in self.api.configs.item(category, item).get("values", [])]

    def fixture(self) -> None:
        ws.load_fixture(self.api, ws.MODE_BARS)
        self.noise()

    def write(self, address: int, data: bytes) -> None:
        stop_point()
        self.api.machine.writemem(address, data, idempotent=True)

    def reset(self) -> None:
        self.api.machine.reset(force=True)

    def run_program(self, kind: str) -> None:
        if kind == "prg":
            code, _, body = self.api.runners.upload("run_prg", assembler.assemble(ws.FIXTURE_SOURCE))
        else:
            code, _, body = self.api.runners.upload("sidplay", psid_tune())
        expect(code == 200, f"the {kind} runner answered HTTP {code}: {body[:160]!r}")

    def _control(self, command: int, payload: bytes = b"") -> bytes:
        stop_point()
        uci = uci_lib.Uci(self.api.machine)
        if not uci_lib.interface_present(uci):
            raise Unsupported("the command interface does not answer")
        return ws.uci_palette(uci, command, payload)

    def get_palette(self) -> bytes:
        rgb = self._control(ws.CTRL_GET_PALETTE)
        expect(len(rgb) == 48, f"GET_PALETTE returned {len(rgb)} bytes")
        return rgb

    def set_palette_colour(self, index: int, rgb: tuple[int, int, int]) -> None:
        self._control(ws.CTRL_SET_PALETTE_COLOR, bytes([index, *rgb]))

    def set_palette(self, rgb: bytes) -> None:
        self._control(ws.CTRL_SET_PALETTE, rgb)

    def sink(self, interface: str, port: int = 0) -> Sink:
        sink = Sink("", interface)
        sink.udp = Receiver(sink, interface, port, self.wired_group, f"{interface}-{len(self._sinks)}")
        sink.address = f"{self.receiver if interface == WIFI else self.wired_group}:{sink.udp.port}"
        sink.udp.start()
        self._sinks.append(sink)
        return sink

    def close_sinks(self) -> None:
        for sink in self._sinks:
            sink.udp.stop()
        self._sinks.clear()

    def menu(self, stream: str, interface: str, start: bool, cancel: bool = False) -> None:
        label = menu_label(stream, interface)
        with self._streams_menu("overlay", "Developer" if stream == DEBUG else "Streams") as (browser, choices):
            found = [c for c in choices if c.endswith(label) and (interface == WIFI) == c.endswith("(WiFi)")]
            expect(len(found) == 1, f"expected one {label!r} entry, got {choices}")
            expect((found[0].strip() != label) == (not start),
                   f"the menu does not offer to {'start' if start else 'stop'} {label}: {choices}")
            browser.choose_overlay_item(choices, found[0], seek=False)
            if start:
                browser.wait_for_text("Send to")
                browser.press("ESC" if cancel else "ENTER")

    def menu_offers(self, transport: str = "overlay") -> dict[tuple[str, str], str]:
        with self._streams_menu(transport, "Streams") as (browser, choices):
            offers = {}
            for stream, interface in FOUR:
                label = menu_label(stream, interface)
                for choice in choices:
                    if choice.endswith(label):
                        offers[stream, interface] = "start" if choice.strip() == label else "stop"
            for _ in ("Streams", "tasks"):      # a menu that closes under them would open again with them
                browser.press("ESC")
            return offers

    @contextlib.contextmanager
    def _streams_menu(self, transport: str, category: str):
        from ui_backend import make_browser  # noqa: PLC0415 - only the menu suites need the UI
        browser = make_browser(transport, self.api.host, self.api.rest.password, self.api.rest.timeout)
        try:
            browser.backend.ensure_ready()
            categories = browser.open_task_menu()
            before = browser.rows()
            browser.choose_overlay_item(categories, category)
            yield browser, browser.wait_for_overlay(before)
        finally:
            browser.close()

    def saved_settings(self):
        sys.path.insert(0, bootstrap.directory("e2e", "av"))
        import wifi_stream_menu_test  # noqa: PLC0415 - the one implementation of this restore
        return wifi_stream_menu_test.preserved_settings(self.api)

    def dma(self, stream: str, start: bool, destination: str = "", ticks: int = 0) -> None:
        stop_point()
        sys.path.insert(0, bootstrap.directory("e2e", "network"))
        sys.path.insert(0, bootstrap.directory("soak", "network"))
        import stream_routing_test  # noqa: PLC0415
        stream_routing_test.control(self.api, "DMA", stream, "start" if start else "stop",
                                    destination or None, ticks)

    def broken_screenshot(self, kind: str) -> None:
        stop_point()
        password = f"X-Password: {self.api.rest.password}\r\n" if self.api.rest.password else ""
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
            sock.settimeout(REQUEST_S)
            if kind == "slow":
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 2048)
            sock.connect((self.api.host, self.api.target.rest_port))
            sock.sendall(f"GET {SCREENSHOT}?format=raw HTTP/1.1\r\nHost: {self.api.host}\r\n{password}"
                         f"Connection: close\r\n\r\n".encode())
            if kind == "half":
                sock.recv(4096)
            elif kind == "slow":
                for _ in range(20):
                    sock.recv(512)
                    time.sleep(0.05)
                while sock.recv(65536):
                    pass


def psid_tune() -> bytes:
    """A PSID whose init sets one sustained noise voice and whose play routine only returns."""
    code = bytearray()
    for register, value in ((0, 0x00), (1, 0xC0), (6, 0xF0), (24, 0x0F), (4, 0x81)):
        code += bytes((0xA9, value, 0x8D, register, 0xD4))
    play = 0x1000 + len(code) + 1
    code += b"\x60\x60"
    header = bytearray(0x7C)
    header[:4] = b"PSID"
    for at, value in ((4, 2), (6, 0x7C), (8, 0x1000), (10, 0x1000), (12, play), (14, 1), (16, 1)):
        header[at:at + 2] = value.to_bytes(2, "big")
    return bytes(header) + bytes(code)


def menu_label(stream: str, interface: str) -> str:
    name = {VIDEO: "VIC Stream", AUDIO: "Audio Stream", DEBUG: "Debug Stream"}[stream]
    return name + (" (WiFi)" if interface == WIFI else "")


# ------------------------------------------------------------------ the model --


@dataclass(frozen=True)
class Running:
    """A stream that should run."""

    stream: str
    interface: str
    ip: str                                   # "address:port" as the list reports it
    options: tuple[tuple[str, object], ...] = ()   # as given to the start
    origin: str = "rest"                      # "rest", "menu" or "dma"
    limited: bool = False                     # a time limit counts down

    @property
    def key(self) -> tuple[str, str]:
        return self.stream, self.interface

    def option(self, name: str, default: object) -> object:
        return dict(self.options).get(name, default)

    @property
    def palette(self) -> int:
        return int(self.option("palette", 0))

    @property
    def interval(self) -> int:
        return int(self.option("frame_interval", 1))

    @property
    def mode(self) -> str:
        return str(self.option("channel_mode", "auto")) if self.interface == WIFI else "stereo"

    @property
    def rate(self) -> int:
        return int(self.option("sample_rate", 48000))

    def entry(self) -> dict:
        """The entry of GET /v1/streams without source_ip and stops_in_ms (stream_info_json)."""
        entry = {"stream": self.stream, "interface": self.interface, "ip": self.ip}
        wifi = self.interface == WIFI
        if self.stream == VIDEO:
            entry.update(encoding="context" if wifi else "raw", frame_interval=self.interval, palette=self.palette)
        elif self.stream == AUDIO:
            entry.update(encoding="rice" if wifi else "pcm", sample_rate=self.rate, channel_mode=self.mode)
        return entry


LIST_ORDER = ((VIDEO, ETHERNET), (VIDEO, WIFI), (AUDIO, ETHERNET), (AUDIO, WIFI), (DEBUG, ETHERNET))


def number_of(data: bytes) -> int:
    return data[0] | data[1] << 8


@dataclass
class Counts:
    received: int = 0
    missing: int = 0


class Rig:
    """The model and the checks. One per suite run."""

    def __init__(self, bench: Bench, wifi: bool = True, shots: bool = True) -> None:
        self.bench = bench
        self.wifi, self.shots = wifi, shots
        self.model: dict[tuple[str, str], Running] = {}
        self.standard = "PAL"           # the System Mode that is set
        self.centred: bool | None = None  # the SID setup: True when auto sound has to be mono
        self.silent = False             # the SID cannot be heard
        self.shift = 0
        self.sinks: dict[object, Sink] = {}
        self.last: dict[tuple[str, str], int] = {}
        self.cursor: dict[str, int] = {}     # per receiver address
        self.counts: dict[tuple[str, str], Counts] = {}
        self.restarted: set = set()     # streams the device starts again by itself, from number 0
        self.started_at = 0.0           # when the last start or stop was answered
        self.restart_asked: float | None = None     # a change of the standard the Wi-Fi task has to act on
        self.acted = 0.0                # when the last action that leaves packets on their way was done
        self.left = -DRAIN_S            # when the last action that ended or replaced a stream was done
        self.only_new: bool | None = None   # since mark(): only streams that were off have been started
        self.skips: list[tuple[str, str]] = []
        self._raw = False
        self.on_check: Callable[[], None] | None = None

    # -- streams --

    @property
    def keys(self) -> tuple:
        """The streams this device can be tested with."""
        return tuple(k for k in FOUR if self.wifi or k[1] == ETHERNET)

    def sink(self, key: object, interface: str | None = None, port: int = 0) -> Sink:
        if key not in self.sinks:
            self.sinks[key] = self.bench.sink(interface or key[1], port)
        return self.sinks[key]

    def start(self, stream: str, interface: str, sink: Sink | None = None, **options: object) -> None:
        """Start over REST and enter the stream in the model."""
        sink = sink or self.sink((stream, interface))
        command = "start_wifi" if interface == WIFI else "start"
        code, text = self.bench.call(stream, command, ip=sink.address, **options)
        expect(code == 200, f"{stream}:{command} {options} answered HTTP {code}: {' '.join(text.split())[:160]}")
        self.started(Running(stream, interface, sink.address, tuple(options.items())))

    def done(self, leaves_packets: bool = True) -> None:
        """An action has been answered; a Wi-Fi start or stop takes a while and the old stream runs meanwhile."""
        self.acted = self.bench.now()
        if leaves_packets:
            self.left = self.acted
        self.only_new = False if leaves_packets else self.only_new is not False

    def since(self, mark: float) -> float:
        """From when the packets show the state after the actions that began at `mark`."""
        if self.only_new:
            return mark
        return max(mark, self.acted) + DRAIN_S

    def started(self, running: Running) -> None:
        other = None                # video and debug over Ethernet share hardware: one ends the other
        if running.interface == ETHERNET and running.stream in (VIDEO, DEBUG):
            other = self.model.pop((DEBUG if running.stream == VIDEO else VIDEO, ETHERNET), None)
        self.done(running.key in self.model or other is not None)
        self.started_at = self.acted
        self.model[running.key] = running
        self.last.pop(running.key, None)
        self.restarted.discard(running.key)

    def stop(self, stream: str, interface: str) -> None:
        command = "stop_wifi" if interface == WIFI else "stop"
        code, text = self.bench.call(stream, command)
        expect(code == 200, f"{stream}:{command} answered HTTP {code}: {' '.join(text.split())[:160]}")
        self.stopped(stream, interface)

    def stopped(self, stream: str, interface: str) -> None:
        self.done((stream, interface) in self.model)
        self.started_at = self.acted
        self.model.pop((stream, interface), None)
        self.last.pop((stream, interface), None)

    def stop_all(self) -> None:
        for stream, interface in [*self.keys, (DEBUG, ETHERNET)]:
            self.stop(stream, interface)

    def teardown_streams(self) -> list[str]:
        """Stop every stream, each on its own so that one failure leaves none of the others running."""
        return [f"stop {NAMES[key]}" for key in [*self.keys, (DEBUG, ETHERNET)]
                if not teardown_step(f"stop {NAMES[key]}", lambda k=key: self.stop(*k))]

    def sink_of(self, running: Running) -> Sink:
        for sink in self.sinks.values():
            if sink.address == running.ip:
                return sink
        raise Failure(f"no receiver for {running.ip}")

    # -- the picture and the standard --

    @property
    def lines(self) -> int:
        return MODE_LINES[self.standard]

    def change_picture(self) -> None:
        self.shift = (self.shift + 1) % SHIFTS
        self.bench.write(0xD800, colour_ram(self.shift))
        self.done()

    def set_standard(self, name: str) -> None:
        self.bench.config_set(*ws.SYSTEM_MODE, name)
        # videoStandardChanged notifies the Wi-Fi task only, and it restarts the video stream only.
        if name != self.standard:
            self.restarted.add((VIDEO, WIFI))
            self.restart_asked = self.bench.now()
        self.standard = name
        self.done()

    def wait_restart(self) -> None:
        """The Wi-Fi task restarts its video stream some time after the standard has been stored."""
        asked, self.restart_asked = self.restart_asked, None
        running = self.model.get((VIDEO, WIFI))
        if asked is None or running is None:
            return
        sink = self.sink_of(running)
        self.bench.wait(lambda: any(number_of(d) <= LOSS_FLOOR for d in sink.media(asked)), FIRST_PACKET_S,
                        "the restart of the Wi-Fi video after the change of the standard")
        if self.started_at > asked:     # that packet 0 may be the start's, with the restart still to come
            self.bench.sleep(RESTART_S)
        self.done()

    def with_colour(self, index: int, colour: tuple[int, int, int]):
        """A changed palette colour; the palette that was active is written back, also after a failure."""
        @contextlib.contextmanager
        def changed():
            original = self.bench.get_palette()
            try:
                self.bench.set_palette_colour(index, colour)
                self.done()
                yield
            finally:
                self.bench.set_palette(original)
                self.done()
                expect(self.bench.get_palette() == original, "the palette was not restored")
        return changed()

    def setup(self) -> None:
        self.standard = str(self.bench.config_get(*ws.SYSTEM_MODE) or "PAL").strip()
        self.bench.fixture()
        self.shift = 0

    # -- checks --

    def mark(self) -> float:
        self.only_new = None
        return self.bench.now()

    def check_list(self) -> None:
        listed = self.bench.listed()
        wanted = [self.model[key] for key in LIST_ORDER if key in self.model]
        got = [{k: v for k, v in e.items() if k not in ("source_ip", "stops_in_ms", "bus_mode")} for e in listed]
        expect(got == [r.entry() for r in wanted],
               f"the device lists {got}, expected {[r.entry() for r in wanted]}")
        for entry, running in zip(listed, wanted, strict=True):
            expect(entry["stops_in_ms"] > 0 if running.limited else entry["stops_in_ms"] == 0,
                   f"{NAMES[running.key]}: stops_in_ms is {entry['stops_in_ms']}")
            senders = sr.sender_addresses(self.sink_of(running).senders)
            expect(not senders or entry["source_ip"] in senders,
                   f"{NAMES[running.key]}: listed source {entry['source_ip']}, packets from {senders}")

    def _arrived(self, running: Running, mark: float, pictures: int) -> bool:
        media = self.sink_of(running).media(self.since(mark))
        if running.stream == VIDEO:
            return sum(data[5] >> 7 for data in media) >= pictures
        return len(media) >= (8 if running.stream == AUDIO else 1)

    def wait_arrivals(self, mark: float, pictures: int = 2) -> None:
        for running in list(self.model.values()):
            timeout = FIRST_PACKET_S + pictures * running.interval / MODE_FPS[self.standard]
            self.bench.wait(lambda r=running: self._arrived(r, mark, pictures), timeout,
                            f"packets of {NAMES[running.key]}")

    def check_silence(self, mark: float) -> None:
        start = max(self.since(mark), self.left + DRAIN_S)      # the action may be just before the mark
        used = {running.ip for running in self.model.values()}
        unused = [(key, sink) for key, sink in self.sinks.items() if sink.address not in used]
        if not unused:
            return
        self.bench.wait(lambda: self.bench.now() >= start + QUIET_S, self.bench.now() - start + 4 * QUIET_S,
                        "the silent window")
        for key, sink in unused:
            late = [data for t, data in sink.since(start) if len(data) > 2]
            expect(not late, f"{len(late)} packets arrive at the receiver of {NAMES.get(key, key)}, "
                             f"which no running stream sends to")

    def check_numbers(self, running: Running, mark: float, fresh: bool) -> list[bytes]:
        """Continuity of the packet or block numbers. Returns the datagrams of this check.

        `fresh`: the stream was started after `mark`; a Wi-Fi stream then begins at number 0, or a little
        higher where the first packets were lost."""
        key, sink = running.key, self.sink_of(running)
        log = sink.log
        counts = self.counts.setdefault(key, Counts())
        again = key in self.restarted
        self.restarted.discard(key)
        fresh = fresh or again
        last = None if fresh else self.last.get(key)
        # A restart by the device itself is looked for from the last check on, whenever the action ended.
        seen = last is not None or (again and sink.address in self.cursor)
        start = self.cursor.get(sink.address, 0) if seen else len(log) - len(sink.since(mark))
        end = len(log)
        timed = [(t, d) for t, d in log[start:end] if not sr.is_palette_datagram(d) and len(d) > 2]
        data = [d for _, d in timed]
        if fresh and running.interface == WIFI:
            numbers = [number_of(d) for d in data]
            half = [running.stream == AUDIO and d[3] for d in data]     # the second packet of a divided block
            starts = [i for i, n in enumerate(numbers) if n <= LOSS_FLOOR
                      and (i == 0 or numbers[i - 1] > n or (numbers[i - 1] == n and not half[i]))]
            expect(starts, f"{NAMES[key]}: no packet 0 after the start, so the stream did not start again")
            timed = timed[starts[-1]:]
        elif fresh:
            after = self.since(mark)
            timed = [(t, d) for t, d in timed if t >= after]
        data = [d for _, d in timed]
        received = missing = 0
        for datagram in data:
            number = number_of(datagram)
            if last is not None:
                step = (number - last) & 0xFFFF
                expect(step < 0x8000, f"{NAMES[key]}: number {number} after {last}: the stream started again")
                if step == 0:
                    expect(running.interface == WIFI and running.stream == AUDIO and datagram[3],
                           f"{NAMES[key]}: number {number} twice")
                elif step > 1:
                    missing += step - 1
            received += 1
            last = number
        if last is not None:
            self.last[key] = last
        self.cursor[sink.address] = end
        counts.received += received
        counts.missing += missing
        # Each window is judged on its own: a long run does not make room for a gap.
        # Copies from before the start that is judged do not count.
        repeated = sum(not fresh or (bool(timed) and at >= timed[0][0]) for at in sink.repeated)
        sink.repeated.clear()
        expect(repeated <= max(LOSS_FLOOR, MAX_LOSS * received),
               f"{NAMES[key]}: {repeated} of {received} packets came twice")
        expect(missing <= max(LOSS_FLOOR, MAX_LOSS * received),
               f"{NAMES[key]}: {missing} packets lost of {received + missing}"
               + (f", and this computer dropped {sink.udp.overflowed} since the start of the suite"
                  if sink.udp and sink.udp.overflowed else ""))
        return data

    def trim(self, before: float) -> None:
        """Forget what the checks have seen, so that a long run does not fill the memory."""
        for sink in self.sinks.values():
            drop = 0
            limit = self.cursor.get(sink.address, len(sink.log))
            while drop < limit and sink.log[drop][0] <= before:
                drop += 1
            del sink.log[:drop]
            if sink.address in self.cursor:
                self.cursor[sink.address] -= drop

    def check_format(self, running: Running, datagrams: list[bytes]) -> None:
        name = NAMES[running.key]
        wifi = running.interface == WIFI
        if running.stream == AUDIO:
            for data in datagrams:
                if not wifi:
                    expect(len(data) == sr.WIRED_AUDIO_PACKET_BYTES, f"{name}: a packet of {len(data)} bytes")
                    continue
                flags = data[2]
                expect(not flags >> 4 and bool(flags & sr.SOUND_HALF_RATE) == (running.rate == 24000),
                       f"{name}: format byte {flags:#04x} in a stream of {running.rate} Hz")
                mono = bool(flags & sr.SOUND_MONO)
                if running.mode != "auto":
                    expect(mono == (running.mode == "mono"), f"{name}: format {flags:#04x} in {running.mode}")
                elif self.centred is not None:
                    expect(mono == self.centred, f"{name}: auto sends {'mono' if mono else 'stereo'} "
                                                 f"with the SID {'centred' if self.centred else 'panned'}")
        elif running.stream == VIDEO:
            encoding = sr.ENCODING_CONTEXT if wifi else sr.ENCODING_RAW
            for data in datagrams:
                expect(data[10] == encoding, f"{name}: encoding {data[10]}")
                last = data[5] >> 7
                height = 2 * data[8] if wifi else (data[4] | (data[5] & 0x7F) << 8) + data[8]
                expect(not last or height == self.lines,
                       f"{name}: a picture of {height} lines in {self.standard}")

    def frames(self, running: Running, mark: float) -> list[sr.Frame]:
        return frames_of(self.sink_of(running).datagrams(mark))

    def check_screenshot(self, mark: float) -> None:
        """Raw and PNG in turn: the known picture, and the picture of every video stream."""
        if not self.shots:
            return
        self._raw = not self._raw
        before = self.bench.listed()
        code, body = self.bench.screenshot(self._raw)
        expect(code == 200, f"screenshot answered HTTP {code}: {body[:120]!r}")
        lines, indices = screenshot_picture(body, self._raw)
        expect(lines == self.lines, f"a screenshot of {lines} lines in {self.standard}")
        expect(shift_of(indices, lines) == self.shift, "the screenshot shows an old picture")
        after = self.bench.listed()
        strip = ("stops_in_ms",)
        expect([{k: v for k, v in e.items() if k not in strip} for e in before]
               == [{k: v for k, v in e.items() if k not in strip} for e in after],
               f"a screenshot changed the list from {before} to {after}")
        for running in self.model.values():
            if running.stream != VIDEO:
                continue
            frames = self.frames(running, self.since(mark))
            expect(frames, f"{NAMES[running.key]}: no complete picture")
            expect(frames[-1].indices == indices,
                   f"{NAMES[running.key]}: its picture differs from the screenshot")

    def check_equal(self, start: float) -> None:
        """Wi-Fi against Ethernet for the pictures and the samples from `start` on."""
        both = [self.model.get((stream, i)) for stream in (VIDEO, AUDIO) for i in (ETHERNET, WIFI)]
        if both[0] and both[1]:
            wired, wifi = (self.frames(r, start) for r in both[:2])
            expect(wired and wifi, "no picture to compare")
            expect(wired[-1].indices == wifi[-1].indices, "the Wi-Fi picture differs from the Ethernet picture")
        if both[2] and both[3] and not self.silent:     # silence has nothing to find the offset by
            # One may have begun a while after the other; only the time both were running can be compared.
            sinks = [self.sink_of(r) for r in both[2:]]
            firsts = [next((t for t, d in sink.since(start) if not sr.is_palette_datagram(d)), start) for sink in sinks]
            deadline = self.bench.now() + OVERLAP_S
            while True:     # held back packets are older than the start of the wired stream, a gap leaves less to compare
                wired, wifi = (sink.media(max(firsts)) for sink in sinks)
                result = sc.compare_audio(wired, wifi, both[3].mode, both[3].rate)
                if result.compared >= max(1, result.needed * result.received) or self.bench.now() > deadline:
                    break
                self.bench.sleep(DRAIN_S)
            result.check()

    def check(self, mark: float, touched: tuple = (), pictures: int = 2, shot: bool = True) -> None:
        """Every check of the model, after an action that began at `mark` and touched `touched`."""
        self.check_streams(mark, touched, pictures)
        if shot:
            self.check_screenshot(mark)
        self.check_equal(self.since(mark))
        if self.on_check:
            self.on_check()

    def check_streams(self, mark: float, touched: tuple = (), pictures: int = 2) -> None:
        """The list, the packets of the running streams and the silence of the others."""
        self.trim(mark - 1.0)
        self.check_list()
        self.wait_restart()
        self.wait_arrivals(mark, pictures)
        self.check_silence(mark)
        for running in list(self.model.values()):
            if running.stream == DEBUG:
                continue
            fresh = running.key in touched
            datagrams = self.check_numbers(running, mark, fresh)
            if fresh and running.interface == WIFI:
                self.check_format(running, datagrams)
            else:
                self.check_format(running, self.sink_of(running).media(self.since(mark)))

    def healthy(self) -> None:
        """All off, the list empty, nothing arrives, the device answers."""
        mark = self.mark()
        self.stop_all()
        mark = self.mark()
        self.check_list()
        self.check_silence(mark)
        self.bench.version_answers()

    def heap_back(self, before: int | None, what: str) -> None:
        if before is None:
            return
        deadline = self.bench.now() + 3.0       # the HTTP server frees the answer after it is sent
        while (free := self.bench.heap()) < before - wl.HEAP_TOLERANCE and self.bench.now() < deadline:
            self.bench.sleep(0.2)
        expect(free >= before - wl.HEAP_TOLERANCE,
               f"{what}: the free heap fell from {before} to {free} bytes")


# ----------------------------------------------------------------------- suite --


@dataclass
class Level:
    name: str
    deep: bool = field(init=False)

    def __post_init__(self) -> None:
        self.deep = self.name == "deep"


def current_level() -> Level:
    return Level("deep" if profiles.includes(profiles.DEEP) else "standard")


def probe(bench: Bench) -> tuple[bool, bool, list[str]]:
    """Whether the device has Wi-Fi streams and screenshots, and why not."""
    reasons = []
    sink = bench.sink(WIFI)
    wifi = False
    code, text = bench.call(AUDIO, "start_wifi", ip=sink.address)
    reason = " ".join(text.split())
    if code == 200:
        try:
            bench.wait(lambda: sink.log, FIRST_PACKET_S, "a first Wi-Fi sound packet")
            wifi = True
        finally:
            bench.call(AUDIO, "stop_wifi")
    # As wifi_stream.start_wifi(probe=True): any other 503 is a failure of a device that has the streams.
    elif (code == 501 or (code == 503 and "wifi link is down or has no ip address" in reason.lower())
          or (code == 404 and '"errors"' not in text)):
        reasons.append(f"no Wi-Fi streams (HTTP {code}: {reason[:80]})")
    else:
        raise Failure(f"audio:start_wifi answered HTTP {code}: {reason[:160]}")
    code, body = bench.screenshot(True)
    shots = code == 200
    if not shots:
        expect(code in (404, 501), f"screenshot answered HTTP {code}: {body[:120]!r}")
        reasons.append(f"no screenshots (HTTP {code})")
    return wifi, shots, reasons


def run_cases(rig: Rig, cases, level: Level) -> None:
    """Each case is (label, function, needs): needs is a set out of "wifi", "shots"."""
    for label, function, needs in cases:
        missing = [n for n in needs if not getattr(rig, n)]
        if missing:
            check_start(label)
            check_skip(f"the device has no {' and no '.join(missing)}")
            continue
        with check(label):
            function(rig, level)
        for part, reason in rig.skips:
            check_start(part)
            check_skip(reason)
        rig.skips.clear()


def add_bench_arguments(parser) -> None:
    """Beside cli.add_device_arguments, which each suite calls itself so that the registry sees it."""
    parser.add_argument("--receiver", default=None, help="this host's address as the device sees it")
    parser.add_argument("--receiver-name", default=None, help="a DNS name of this host that the device resolves")


def main(suite: str, parser, cases, budgets: dict[str, float], report: tuple, menu: bool = False,
         settings: tuple = (), uci: bool = False, argv: list[str] | None = None) -> int:
    """Run a suite: skip, run the cases, restore, report the duration.

    `settings` are (category, item) pairs that the cases change, read before and put back after.
    `uci`: the cases use the command interface, which is switched on for the run.
    `report` is (suite_ok, suite_fail, suite_skip), passed in so that each suite file names its closing lines."""
    args = parser.parse_args(argv)
    level = current_level()
    started = time.monotonic()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    bench = DeviceBench(api, args.receiver, args.receiver_name)
    failure, reasons = "", []
    original: dict = {}
    failed_restores: list[str] = []
    ws.not_restored()       # only what fails in this run
    try:
        wifi, shots, reasons = probe(bench)
        switch = (ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE)
        # Everything is read before anything is changed: a setting that cannot be read ends the run here.
        for category, item in (ws.SYSTEM_MODE, *((switch,) if uci else ()), *settings):
            value = bench.config_get(category, item)
            if value is not None:
                original[category, item] = value
        if uci and switch in original:
            bench.config_set(*switch, "Enabled")
        rig = Rig(bench, wifi, shots)
        rig.args = args
        with (bench.saved_settings() if menu else contextlib.nullcontext()):
            try:
                rig.setup()
                run_cases(rig, cases, level)
            finally:
                STOPPING.clear()
                failed_restores += rig.teardown_streams()
    except Exception as exc:  # noqa: BLE001 - every failure still restores and reports
        failure = format_exception(exc)
    finally:
        for (category, item), value in original.items():
            if not teardown_step(f"restore {item}", lambda c=category, i=item, v=value: restore(bench, c, i, v)):
                failed_restores.append(f"restore {category} / {item} (was {value!r})")
        if original:
            ws.restore_step("close the menu", api.machine.close_menu_from_anywhere)
            ws.restore_step("reset the C64", bench.reset)
        bench.close_sinks()
    seconds = time.monotonic() - started
    budget = budgets[level.name]
    detail(f"duration {seconds:.0f}s at level {level.name}, budget {budget:.0f}s"
           + (" (over budget)" if seconds > budget else ""))
    failed_restores += ws.not_restored()       # those of saved_settings and of the teardown
    if failed_restores:
        failure = "; ".join(filter(None, (failure, "not restored: " + ", ".join(failed_restores))))
    skipped = "; ".join(reasons) + "; the other parts passed" if reasons else ""
    return ws.close_suite(suite, report, failure, skipped)


def restore(bench: Bench, category: str, item: str, value: str) -> None:
    """Put a setting back and read it again."""
    if bench.config_get(category, item) != value:
        bench.config_set(category, item, value)
    got = bench.config_get(category, item)
    expect(got == value, f"{category} / {item} is {got!r}, was {value!r}")


def parallel(functions: list[Callable[[], None]], timeout: float = 120.0) -> None:
    """Run each in a thread of its own; raise the first failure."""
    errors: list[str] = []

    def guard(function):
        try:
            function()
        except Exception as exc:  # noqa: BLE001 - reported by the caller's thread
            errors.append(format_exception(exc))

    threads = [threading.Thread(target=guard, args=(f,), daemon=True) for f in functions]
    deadline = time.monotonic() + timeout
    try:
        for thread in threads:
            thread.start()
        while any(thread.is_alive() for thread in threads):
            expect(time.monotonic() < deadline, "a client never finished")
            for thread in threads:
                thread.join(0.05)
    except BaseException:
        # No thread may go on changing the device while the restore runs.
        STOPPING.set()
        for thread in threads:
            if thread.ident is not None:        # it was started
                thread.join(2 * REQUEST_S)
        STOPPING.clear()
        raise
    expect(not errors, f"{len(errors)} clients failed: {errors[:3]}")
