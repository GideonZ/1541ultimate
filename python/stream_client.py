"""Ultimate 64 stream viewer (Python 3.8+, no external packages)."""
import argparse
from collections import deque
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import threading
import time
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import Request, build_opener, ProxyHandler
import webbrowser

LATE_START = 2         # seconds in which a start can still run after its answer was due

# The formats this viewer reads, as the list of the streams names them.
FORMATS = {("video", "ethernet"): "raw", ("video", "wifi"): "context", ("audio", "ethernet"): "pcm", ("audio", "wifi"): "rice"}

PALETTE = bytes.fromhex("000000 efefef 8d2f34 6ad4cd 9835a4 4cb442 2c29b1 efef5d "
                        "984e20 5b3800 d1676d 4a4a4a 7b7b7b 9fef93 6d6aef b2b2b2")

# A packet this many numbers behind is a late duplicate; a larger step back is a restarted stream.
REORDER = 8
# A larger step forward is a restarted stream: Wi-Fi video begins at packet 0 after a PAL/NTSC change.
RESTART = 1000
FRAME_RESUME_S = 6.0   # longer than 255 frames at 50 Hz

PICTURE_PAYLOAD = 1440
MAX_PICTURE_CODE = 384 * 272 * 4 * 2 + 4

# Over Wi-Fi a block of 8 ms has this many pairs at 48 kHz, half of it at 24 kHz. A packet with SOUND_FULL
# complete bytes ends after an even number of pairs, and the block goes on in a second packet.
SOUND_PAIRS = 384
SOUND_FULL = 1424
BLOCKS_AHEAD = 250      # a step of up to this many blocks is the next block or a gap
BLOCKS_BEHIND = 16      # a packet of up to this many blocks back is late

def sound_packet(data):
    """One Wi-Fi sound packet: the first pair of its block, the pairs as 16 bit stereo PCM, and whether it is mono.

    About 16% of one core of an Intel i7-6700K at 125 packets a second of stereo at 48 kHz."""
    if not 4 < len(data) <= 1440 or data[2] >> 4 or data[2] & 6 == 6:
        raise ValueError("Invalid audio packet")
    flags, mono = data[2], bool(data[2] & 4)
    size = SOUND_PAIRS // 2 if flags & 8 else SOUND_PAIRS
    first = 2 * data[3]
    if first and (first >= size or flags & 12):     # only stereo at 48 kHz is divided
        raise ValueError("Invalid audio packet")
    body = data[4:]
    held = count = at = 0               # bits not yet used, the next one lowest
    before, difference, mean = [0, 0], [0, 0], [1024, 1024]
    pcm = []
    limit = 8 * (SOUND_FULL - 4)
    channels = (0,) if mono else (0, 1)
    for i in range(size - first):
        for c in channels:
            if count < 32:
                chunk = body[at:at + 8]
                held |= int.from_bytes(chunk, "little") << count
                count += 8 * len(chunk)
                at += len(chunk)
            k = (mean[c] >> 4).bit_length()
            ones = (~held & (held + 1)).bit_length() - 1
            if ones < 8:
                used = ones + 1 + k
                u = ones << k | (held >> (ones + 1)) & ((1 << k) - 1)
            else:
                used, u = 28, (held >> 8) & 0xFFFFF
            if used > count:
                raise ValueError("Short audio packet")
            held >>= used
            count -= used
            d = -(u >> 1) - 1 if u & 1 else u >> 1
            if flags >> c & 1 and i >= 2:
                d += difference[c]
            before[c] += d
            difference[c] = d
            mean[c] += u - (mean[c] >> 3)
        left = before[0]
        right = left if mono else left + before[1]
        pcm.append(left)
        pcm.append(right)
        if i & 1 and 8 * at - count >= limit:
            break
    if first + len(pcm) // 2 != size and (first or flags & 12):
        raise ValueError("Invalid audio packet")
    end = 4 + (8 * at - count + 7) // 8
    if end == 770 and data[-1] == 0:
        end = 771               # one more byte of 0, because 770 bytes are Ethernet sound
    if end != len(data) or len(data) == 770 or not -32768 <= min(pcm) <= max(pcm) <= 32767:
        raise ValueError("Invalid audio packet")
    return first, struct.pack("<{}h".format(len(pcm)), *pcm), mono

def audio_record(rate, mono, missing, pcm):
    """The page's sound record: rate, mono, pairs that are missing before these, stereo PCM."""
    return struct.pack("<IBI", rate, mono, missing) + pcm

class Audio:
    """Turns sound packets into records, and finds what is missing between them."""

    def __init__(self):
        self.block = None       # number of the newest block, over Ethernet of the newest packet
        self.size = SOUND_PAIRS
        self.filled = 0         # pairs of that block that have arrived
        self.rate = 48000
        self.mono = None
        self.unknown = False
        self.lost = 0           # packets of Wi-Fi sound that are missing

    def feed(self, data, wifi):
        """The record of one packet, or None for a packet that adds nothing."""
        if not wifi:
            if len(data) != 770:
                raise ValueError("Invalid audio packet")
            number = int.from_bytes(data[:2], "little")
            if self.block is not None and (self.block - number) % 65536 <= REORDER:
                return None         # repeated or late
            self.block, self.mono = number, False
            return audio_record(48000, False, 0, data[2:])
        if not 4 < len(data) <= 1440 or len(data) == 770:
            raise ValueError("Invalid audio packet")
        number, flags = struct.unpack_from("<HB", data)
        # Of a packet in an unknown format only the number and the format mean anything.
        unknown = bool(flags >> 4)
        if unknown:
            if not self.unknown:
                print("Unknown sound format {}: playing silence".format(flags >> 4))
                self.unknown = True
            first, pcm, mono, size, rate = 0, b"", False, self.size, self.rate
        else:
            first, pcm, mono = sound_packet(data)
            size = SOUND_PAIRS // 2 if flags & 8 else SOUND_PAIRS
            rate = 24000 if flags & 8 else 48000
        missing = 0
        if number == self.block:
            if not first or first != self.filled or (size, mono) != (self.size, self.mono):
                return None     # a repeated packet, or one of a stream that ran before
        elif self.block is not None:
            step = (number - self.block) % 65536
            if step >= 65536 - BLOCKS_BEHIND:
                return None     # late
            # Otherwise the stream has started again, or was away too long, which leaves nothing to fill.
            if step <= BLOCKS_AHEAD:
                unfinished = self.size - self.filled
                missing = unfinished + (step - 1) * size + first
                self.lost += (unfinished > 0) + step - 1 + (first > 0)
        self.block, self.size, self.rate = number, size, rate
        self.mono = None if unknown else mono
        if unknown:
            pcm = bytes(4 * size)
        self.filled = first + len(pcm) // 4
        return audio_record(rate, mono, missing, pcm)

class Video:
    def __init__(self):
        self.pixels = bytearray(272 * 192)
        self.height = 272
        self.palette = PALETTE
        self.number = None
        self.ended = False
        self.extent = 0
        self.chunks = {}
        self.last = None
        self.last_at = None
    def feed(self, data):
        """("palette", RGB), ("frame", packed pixels or None) for Ethernet, ("code", record or None) for Wi-Fi."""
        if len(data) <= 12:
            raise ValueError("Short video packet")
        _, number, line, width, count, bpp, encoding = struct.unpack_from("<HHHHBBH", data)
        if len(data) == 60 and line == 239 and encoding == 1:
            if width != 384 or count != 1 or bpp != 4:
                raise ValueError("Invalid video header")
            self.palette = data[12:]
            return "palette", self.palette
        if width != 384 or bpp != 4 or encoding not in (0, 2):
            raise ValueError("Invalid video header")
        last, position = bool(line & 0x8000), line & 0x7fff
        body = data[12:]
        if encoding == 2:
            if (len(body) > PICTURE_PAYLOAD or (not last and len(body) != PICTURE_PAYLOAD)
                    or position * PICTURE_PAYLOAD + len(body) > MAX_PICTURE_CODE or (last and count > 136)):
                raise ValueError("Invalid video code")
        elif not count or position + count > 272 or len(body) != count * 192:
            raise ValueError("Invalid video lines")
        result = "code" if encoding == 2 else "frame"
        frame = None
        now = time.monotonic()
        step = 1 if self.number is None else (number - self.number) % 65536
        resumed = self.last_at is not None and now - self.last_at > FRAME_RESUME_S
        if step >= 32768 and not resumed:
            return None, None
        self.last_at = now
        if encoding == 2 and last and position == 0 and count == 0:
            return result, None
        if step or resumed:
            if self.number is not None and not self.ended and encoding == 0:
                frame = self.picture()
            self.number, self.ended, self.extent = number, False, 0
            self.chunks, self.last = {}, None
        if self.ended:
            return result, frame
        if encoding == 2:
            if self.last is not None and (position > self.last
                                          or last and (position, 2 * count) != (self.last, self.extent)):
                raise ValueError("Packet conflicts with the end of the picture")
            if position in self.chunks:
                return result, frame
            self.chunks[position] = body
            if last:
                self.last, self.extent = position, 2 * count
                self.chunks = {index: chunk for index, chunk in self.chunks.items() if index <= position}
            # A picture needs all its packets; with one missing, the page keeps the previous picture.
            if self.last is not None and all(i in self.chunks for i in range(self.last + 1)):
                self.ended = True
                frame = struct.pack("<H", self.extent) + b"".join(self.chunks[i] for i in range(self.last + 1))
        else:
            # Each packet replaces only its own lines, preserving lost lines.
            end = position + count
            self.pixels[position * 192:end * 192] = body
            self.extent = max(self.extent, end)
            if self.extent > 240 or (last and end == 240):
                self.height = 272 if self.extent > 240 else 240
            if last:
                self.ended, frame = True, self.picture()
        return result, frame
    def picture(self):
        return bytes(self.pixels[:self.height * 192])

class Stats:
    def __init__(self):
        self.last = self.frame = None
        self.lost = self.octets = 0
    def note(self, data, wifi_video=False):
        number = int.from_bytes(data[:2], "little")
        step = 1 if self.last is None else (number - self.last) % 65536
        if wifi_video:
            frame = int.from_bytes(data[2:4], "little")
            field = int.from_bytes(data[4:6], "little")
            zero_picture = field == 0x8000 and data[8] == 0 and self.last != 0
            if ((frame != self.frame or zero_picture) and number == field & 0x7fff
                    and self.last is not None and self.last < 65536 - REORDER):
                step = number + 1
            self.frame = frame
        if step and 65536 - step > REORDER:
            if step <= RESTART:
                self.lost += step - 1
            self.last = number
        self.octets += len(data)

def api(args, path, method="GET", **params):
    url = "http://" + args.host + "/v1/" + path + "?" + urlencode(params)
    headers = {"X-Password": args.password} if args.password is not None else {}
    with build_opener(ProxyHandler({})).open(Request(url, headers=headers, method=method), timeout=5) as response:
        return response.read()

def screenshot(args, fmt="png"):
    try:
        return api(args, "machine:screenshot", format=fmt)
    except HTTPError as exc:
        if exc.code == 501:
            raise ValueError("Device lacks the Wi-Fi stream hardware block required for screenshots.")
        raise

def reason(exc):
    """The message of the device when it refused a request."""
    try:
        return "; ".join(json.loads(exc.read())["errors"]) or str(exc)
    except (AttributeError, OSError, ValueError, KeyError, TypeError):
        return str(exc)

# What a request to the device can raise.
FAILED = (OSError, ValueError, http.client.HTTPException)

def record(kind, data):
    return struct.pack("<I", 1 + len(data)) + kind + data

class Client:
    def __init__(self, args):
        self.args, self.lock = args, threading.Lock()
        self.ip = args.local_ip
        if self.ip is None:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
                probe.connect((args.host.split(":")[0], 80))
                self.ip = probe.getsockname()[0]
        address = ipaddress.IPv4Address(self.ip)
        if address.is_multicast or address.is_unspecified or int(address) == 0xffffffff:
            raise ValueError("Local IP must be a single host address")
        self.started, self.unanswered = set(), set()
        self.listed = False
        self.turn = 0
        self.sockets = self.bind()
        self.viewer = None
        self.closed = False
        self.streams = 0        # counts the switches, for the page
        self.reset(args.interface)
    def bind(self):
        """Sockets for the next start. Its ports differ from those of the nine starts before, so that nothing of them is
        taken for the new stream: both interfaces of the device can have the same address."""
        sockets, turn = {}, self.turn
        self.turn = (turn + 1) % 10
        try:
            for kind in ("video", "audio"):
                if kind == "audio" and self.args.no_audio:
                    continue
                sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
                sockets[sock] = kind
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
                port = getattr(self.args, kind + "_port")
                sock.bind((self.ip, port and port + 10 * turn))
                sock.setblocking(False)
        except BaseException:
            for sock in sockets:
                sock.close()
            raise
        return sockets
    def new_sockets(self, running, interface):
        """Sockets for the next start that no stream of the other interface is sent to."""
        sockets = self.bind() if self.streams > 1 else self.sockets
        for _ in range(10):
            own = {"{}:{}".format(self.ip, sock.getsockname()[1]) for sock in sockets}
            if not any(item["ip"] in own and item["interface"] != interface for item in running or ()):
                break
            if sockets is not self.sockets:
                for sock in sockets:
                    sock.close()
            sockets = self.bind()
        return sockets
    def reset(self, interface):
        self.interface, self.video = interface, Video()
        self.stats = {kind: Stats() for kind in ("video", "audio")}
        # The address that each stream comes from, None for the first one that sends a valid packet. Nothing else is
        # played: a packet of the other interface can still arrive, and Wi-Fi sound taken for samples is loud noise.
        self.senders, self.other = {}, None
        self.streams += 1
        self.sound = Audio()
        self.pictures, self.audio = [], deque(maxlen=40)   # records for the page
        self.report, self.frames, self.drawn = b"", 0, 0
        self.since = self.last_packet = time.monotonic()
        self.hinted = False
    def running(self):
        """The streams of the device, or None from firmware without the list. That has no Wi-Fi streams."""
        try:
            streams = json.loads(api(self.args, "streams"))["streams"]
            self.listed = True
            return [{name: item.get(name) for name in ("stream", "interface", "ip", "source_ip", "encoding")}
                    for item in streams]
        except HTTPError as exc:
            if exc.code in (404, 501) and not self.listed:
                return None
            raise
        except (AttributeError, KeyError, TypeError):
            raise ValueError("The device sent a list of streams that cannot be read") from None
    def own(self, running, kind, interface):
        """The entry of the stream that this viewer started."""
        port = next(sock for sock, name in self.sockets.items() if name == kind).getsockname()[1]
        for item in running:
            if (item["stream"], item["interface"], item["ip"]) == (kind, interface, "{}:{}".format(self.ip, port)):
                return item
        return None
    def stop(self):
        for key in list(self.started):
            kind, interface = key
            for again in (True, False):
                try:
                    running = self.running()
                    # Another program may have started the stream for itself since.
                    own = running is None or self.own(running, kind, interface)
                    if own:
                        api(self.args, "streams/" + kind + (":stop_wifi" if interface == "wifi" else ":stop"), "PUT")
                    if own or key not in self.unanswered or not again:
                        self.started.remove(key)
                        self.unanswered.discard(key)
                        break
                except FAILED as exc:
                    if not again:
                        print("Stop failed:", reason(exc))
                if again:
                    time.sleep(LATE_START)
    def check_free(self, running, interface):
        """The device has one receiver for each stream and interface, and a start would replace it."""
        for kind in self.sockets.values():
            for item in running:
                # A video start over Ethernet also ends the debug stream.
                if item["interface"] == interface and (
                        item["stream"] == kind and not self.own([item], kind, interface)
                        or (item["stream"], kind, interface) == ("debug", "video", "ethernet")):
                    raise ValueError("The {} stream over {} goes to {}. Stop it there first, or use the other "
                                     "interface.".format(item["stream"], interface, item["ip"]))
    def switch(self, interface):
        with self.lock:
            if self.closed:
                raise ValueError("Viewer is shutting down")
            running = self.running()
            if running is not None:
                self.check_free(running, interface)
            elif interface == "wifi":
                raise ValueError("This firmware has no Wi-Fi streams")
            sockets = self.new_sockets(running, interface)
            stopping = bool(self.started)
            try:
                self.stop()
                if self.started:
                    raise ValueError("Could not stop current streams")
                self.reset(self.interface)      # nothing of the old stream is played from here on
                if stopping and running is not None:
                    self.check_free(self.running(), interface)      # stopping can take a second
            except BaseException:
                if sockets is not self.sockets:
                    for sock in sockets:
                        sock.close()
                raise
            if sockets is not self.sockets:
                old, self.sockets = self.sockets, sockets
                for sock in old:
                    sock.close()
            self.reset(interface)
            try:
                for sock, kind in self.sockets.items():
                    options = {"palette": 1} if kind == "video" else {}
                    if interface == "wifi":
                        for name in ("frame_interval",) if kind == "video" else ("channel_mode", "sample_rate"):
                            options[name] = getattr(self.args, name)
                        options = {name: value for name, value in options.items() if value is not None}
                    # Recorded before the request so a lost reply still gets a stop.
                    self.started.add((kind, interface))
                    self.unanswered.add((kind, interface))
                    try:
                        api(self.args, "streams/" + kind + (":start_wifi" if interface == "wifi" else ":start"), "PUT",
                            ip="{}:{}".format(self.ip, sock.getsockname()[1]), **options)
                    except HTTPError:
                        self.started.discard((kind, interface))
                        self.unanswered.discard((kind, interface))
                        raise
                    self.unanswered.discard((kind, interface))
                senders = dict.fromkeys(self.sockets.values())
                running = self.running()
                if running is not None:
                    for kind in senders:
                        item = self.own(running, kind, interface)
                        if item is None:
                            raise ValueError("The {} stream did not start, or another program took it".format(kind))
                        if item["encoding"] != FORMATS[kind, interface] or not item["source_ip"]:
                            raise ValueError("The device sends {} over {} in a format that this viewer does not know: {}"
                                             .format(kind, interface, item["encoding"]))
                        if any(other["ip"] == item["ip"] and other["interface"] != interface for other in running):
                            raise ValueError("The device sends to the same port over the other interface. Try again")
                        senders[kind] = item["source_ip"]
                self.senders = senders
            except BaseException:
                self.stop()
                raise
    def queue_picture(self, name, frame):
        kind = b"C" if name == "code" else b"F"
        self.pictures.append(record(kind, frame))
        if len(self.pictures) > 3:
            # A short picture replaces only its top lines. Keep any lower lines it still needs.
            lines = [int.from_bytes(item[5:7], "little") if item[4:5] == b"C" else (len(item) - 5) // 192
                     for item in self.pictures]
            while len(lines) > 3:
                i = next((i for i, height in enumerate(lines[:-1]) if height <= max(lines[i + 1:])), None)
                if i is None:
                    break
                del lines[i], self.pictures[i]

    def receive(self):
        try:
            ready = select.select(list(self.sockets), [], [], 0.05)[0]
        except (OSError, ValueError):       # a switch has closed them
            ready = []
        with self.lock:
            for sock in ready:
                if sock not in self.sockets:
                    continue
                try:
                    data, (sender, _) = sock.recvfrom(65535)
                    kind = self.sockets[sock]
                    if kind not in self.senders or self.senders[kind] not in (None, sender):
                        self.other = sender
                        continue
                    if kind == "video":
                        name, frame = self.video.feed(data)
                        self.senders[kind] = sender
                        if name == "palette":
                            continue
                        if frame is not None:
                            self.queue_picture(name, frame)
                            self.frames += 1
                    else:
                        item = self.sound.feed(data, self.interface == "wifi")
                        self.senders[kind] = sender
                        if item is not None:
                            self.audio.append(item)
                    self.stats[kind].note(data, wifi_video=kind == "video" and self.interface == "wifi"
                                          and name is not None)
                    if kind == "audio" and self.interface == "wifi":
                        self.stats[kind].lost = self.sound.lost     # a half of a block has no number of its own
                    self.last_packet = time.monotonic()
                except (ValueError, BlockingIOError):
                    pass
            now = time.monotonic()
            if not self.hinted and now - self.last_packet >= 3:
                print("No stream packets for 3 seconds. Check the firewall and selected interface.")
                if self.other:
                    print("Packets from {} were dropped, because the device does not name this address. A router that "
                          "changes addresses may be in between.".format(self.other))
                self.hinted = True
            elapsed = now - self.since
            if elapsed >= 1:
                sound = {None: None, False: "stereo", True: "mono"}[self.sound.mono]
                self.report = json.dumps([self.interface, round(self.frames / elapsed, 1),
                    *[(round(s.octets * 8 / elapsed / 1e6, 2), s.lost) for s in self.stats.values()],
                    sound, round(self.drawn / elapsed, 1)]).encode()
                self.frames, self.drawn, self.since = 0, 0, now
                for s in self.stats.values():
                    s.octets = 0
    def records(self, viewer):
        previous, streams = (None, None), self.streams
        while not self.closed:
            with self.lock:
                if self.viewer is not viewer:
                    return
                current = self.video.palette, self.report
                items = [record(k, x) for k, x, old in zip((b"P", b"S"), current, previous) if x and x is not old]
                if self.streams != streams:
                    streams = self.streams
                    items.append(record(b"X", b""))
                items.extend(self.pictures)
                items.extend(record(b"A", a) for a in self.audio)
                self.pictures.clear()
                self.audio.clear()
                previous = current
            if items:
                yield b"".join(items)
            else:
                time.sleep(0.01)

class Handler(BaseHTTPRequestHandler):
    def respond(self, status, data, content="text/plain"):
        self.send_response(status)
        self.send_header("Content-Type", content)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def allowed(self):
        host, port = self.headers.get("Host"), self.server.server_port
        # Browsers omit the default port from Host. Sec-Fetch-Site rejects other web pages.
        if (host == "127.0.0.1:{}".format(port) or port == 80 and host == "127.0.0.1") \
                and self.headers.get("Sec-Fetch-Site", "none") in ("same-origin", "none"):
            return True
        self.send_error(403)
        return False
    def do_PUT(self):
        if not self.allowed():
            return
        # The page reports the pictures it has drawn since its last report.
        if self.path.startswith("/drawn/") and self.path[7:].isdigit():
            with self.server.client.lock:
                self.server.client.drawn += int(self.path[7:])
            return self.respond(200, b"OK")
        if self.path not in ("/wifi", "/ethernet"):
            return self.send_error(404)
        try:
            self.server.client.switch(self.path[1:])
            self.respond(200, b"OK")
        except FAILED as exc:
            self.respond(502, reason(exc).encode())
    def do_GET(self):
        if not self.allowed():
            return
        client = self.server.client
        if self.path == "/":
            return self.respond(200, PAGE.encode(), "text/html; charset=utf-8")
        if self.path == "/screenshot.png":
            try:
                return self.respond(200, screenshot(client.args), "image/png")
            except FAILED as exc:
                return self.respond(502, reason(exc).encode())
        if self.path != "/records":
            return self.send_error(404)
        self.connection.settimeout(2)
        self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 65536)
        with client.lock:
            if client.viewer is not None:
                try:
                    client.viewer.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
            client.viewer = self.connection
            client.audio.clear()
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            for data in client.records(self.connection):
                self.wfile.write(data)
        except OSError:
            pass

# The page decodes Wi-Fi pictures in a Web Worker, so that sound never waits for a picture.
PICTURE_DECODER_JS = r"""
class PictureDecoder {
  constructor() {
    this.a = new Uint16Array(4096); this.b = new Uint16Array(4096); this.pic = new Uint8Array(386 * 273);
    this.ga = new Uint16Array(4096); this.gb = new Uint16Array(4096);
    const rot = (c, k) => ((c << k) | (c >> (12 - k))) & 4095;
    for (let c = 0; c < 4096; c++) { this.ga[c] = c ^ rot(c, 1) ^ rot(c, 9); this.gb[c] = c ^ rot(c, 3) ^ rot(c, 11); }
    // first percentage of an unused entry, by above, left, node
    this.first = new Uint16Array(4096);
    for (let n = 0; n < 16; n++) for (let w = 0; w < 16; w++) for (let node = 1; node < 16; node++) {
      const s = 3 - (31 - Math.clz32(node)), x = ((16 | n) >> (s + 1)) === node, y = ((16 | w) >> (s + 1)) === node, i = n >> s & 1, j = w >> s & 1;
      this.first[n << 8 | w << 4 | node] = x && y && i !== j ? (i ? 300 : 212) : x ? (i ? 480 : 32) : y ? (j ? 480 : 32) : 256;
    }
  }
  // The code of one picture to 384 x 272 colour numbers.
  decode(code) {
    const { a, b, ga, gb, first, pic } = this, end = code.length;
    a.fill(256); b.fill(256); pic.fill(0);
    let at = 3, range = 0xFFFFFF, v = ((code[0] | 0) << 16 | (code[1] | 0) << 8 | (code[2] | 0)) >>> 0;
    for (let y = 1; y <= 272; y++) {               // a border of colour 0 above, left and right
      let o = y * 386 + 1, w = 0;
      for (let x = 0; x < 384; x++, o++) {
        const n = pic[o - 386], c = w | n << 4, i = ga[c | pic[o - 387] << 8], j = gb[c | pic[o - 385] << 8], f = n << 8 | w << 4;
        let node = 1;
        for (let s = 0; s < 4; s++) {
          let p = a[i ^ node], q = b[j ^ node];
          if (p === 256) p = first[f | node];
          if (q === 256) q = first[f | node];
          const bound = (range >>> 9) * ((p + q) >> 1);
          if (v < bound) {
            range = bound; node = node << 1 | 1;
            if (p !== 511) p += (511 - p >> 3) || 1;
            if (q !== 511) q += (511 - q >> 3) || 1;
          } else {
            v -= bound; range -= bound; node <<= 1;
            if (p !== 1) p -= (p >> 3) || 1;
            if (q !== 1) q -= (q >> 3) || 1;
          }
          while (range < 65536) { v = (v << 8 | (at < end ? code[at] : 0)) >>> 0; at++; range <<= 8; }
          // the entry of this bit, not of the next
          const m = node >> 1; a[i ^ m] = p; b[j ^ m] = q;
        }
        w = node & 15; pic[o] = w;
      }
    }
    const out = new Uint8Array(384 * 272);
    for (let y = 0; y < 272; y++) out.set(pic.subarray((y + 1) * 386 + 1, (y + 1) * 386 + 385), y * 384);
    return out;
  }
}
"""

# Fills a gap of `missing` sample pairs between `history` and `next`, both interleaved stereo: the sound before the
# gap goes on with the period that matches it best, fades to silence over 40 ms and blends into `next` over 2 ms.
# It is never louder than the last 20 ms before the gap, on either side.
SOUND_JS = r"""
// Times in seconds: `next` is the end of the queued sound, where the gap and the block after it follow. What of
// the gap has passed is skipped, so that the block is heard when it would have been without the loss.
function playTime(next, now, gap, block) {
  if (next > now + 0.18) return null;         // too much is queued already
  const due = next + gap;                     // when the block is to be heard
  if (due < now) return { at: now + 0.06, skip: gap, next: now + 0.06 + block };
  const skip = Math.max(0, now - next);
  return { at: next + skip, skip, next: due + block };
}
function fillGap(history, missing, next, rate) {
  const gap = new Int16Array(2 * missing), out = next.slice();
  const span = rate / 50, low = rate / 500, high = rate * 0.08, fade = rate * 0.04, have = history.length >> 1;
  const blend = Math.min(rate / 500, next.length >> 1);
  if (!missing || have < span + low) return { gap, next: out };
  const sum = new Float64Array(have);
  for (let i = 0; i < have; i++) sum[i] = history[2 * i] + history[2 * i + 1];
  let best = -2, lag = low;
  for (let k = low; k < high && k + span <= have; k++) {
    let dot = 0, se = 0, te = 0;
    for (let i = have - span; i < have; i++) { const s = sum[i - k], t = sum[i]; dot += s * t; se += s * s; te += t * t; }
    const r = se * te > 0 ? dot / Math.sqrt(se * te) : 0;
    if (r > best + 1e-3) { best = r; lag = k; }
  }
  const peak = [0, 1].map(c => { let p = 0; for (let i = have - span; i < have; i++) p = Math.max(p, Math.abs(history[2 * i + c])); return p; });
  for (let i = 0; i < missing + blend; i++) {
    const level = Math.max(0, 1 - i / fade), from = 2 * (have - lag + i % lag);
    for (let c = 0; c < 2; c++) {
      const value = Math.max(-peak[c], Math.min(peak[c], history[from + c])) * level;
      if (i < missing) gap[2 * i + c] = Math.round(value);
      else {
        const w = blend > 1 ? (i - missing) / (blend - 1) : 1;
        out[2 * (i - missing) + c] = Math.round(next[2 * (i - missing) + c] * w + value * (1 - w));
      }
    }
  }
  return { gap, next: out };
}
"""

# Records: little-endian uint32 length (including type), then P RGB, F packed pixels of an Ethernet picture,
# C uint16 lines + code of a Wi-Fi picture, A uint32 rate + uint8 mono + uint32 missing pairs + int16 stereo PCM,
# S JSON statistics, or X for a new stream: no sound from before it is played.
PAGE = """<!doctype html><meta charset="utf-8"><title>Ultimate 64 streams</title>
<style>body{background:#202020;color:white;font:16px sans-serif;text-align:center}
canvas{image-rendering:pixelated;width:min(96vw,768px);height:auto}button{margin:6px}</style>
<h1>Ultimate 64</h1><button onclick="change('ethernet')">Ethernet</button>
<button onclick="change('wifi')">Wi-Fi</button><button onclick="shot()">Screenshot</button>
<button id="sound">Enable sound</button><p id="stats">Waiting for video</p><canvas width="384" height="272"></canvas>
<script id="decoder" type="text/js-worker">""" + PICTURE_DECODER_JS + """
const decoder=new PictureDecoder();
onmessage=e=>{const pic=decoder.decode(e.data.code);postMessage({lines:e.data.lines,colours:pic},[pic.buffer]);};
</script>
<script>""" + SOUND_JS + """
const canvas=document.querySelector('canvas'), ctx=canvas.getContext('2d');
const stats=document.querySelector('#stats'), sound=document.querySelector('#sound');
let palette=new Uint8Array(48), audio, next=0, gain, frames=[], waiting=[], busy=false, history=new Int16Array(0), playedRate=0, playing=new Set();
const worker=new Worker(URL.createObjectURL(new Blob([document.querySelector('#decoder').textContent],
 {type:'text/javascript'})));
// Skip older pictures when the queue grows, keeping lines that the newer pictures do not cover.
function queue(list,picture){
 list.push(picture);
 while(list.length>3){
  const i=list.findIndex((p,i)=>list.slice(i+1).some(q=>q.lines>=p.lines));
  if(i<0)break;
  list.splice(i,1);
 }
}
function decodeNext(){if(!busy&&waiting.length){worker.postMessage(waiting.shift());busy=true;}}
worker.onmessage=e=>{busy=false;queue(frames,e.data);decodeNext();};
let drawn=0;
function redraw(){if(frames.length){draw(frames.shift());drawn++;}requestAnimationFrame(redraw);}
function reportDrawn(){fetch('/drawn/'+drawn,{method:'PUT'});drawn=0;}
requestAnimationFrame(redraw);setInterval(reportDrawn,1000);
async function change(i){let r=await fetch('/'+i,{method:'PUT'});if(!r.ok)alert(await r.text());}
async function shot(){let r=await fetch('/screenshot.png');if(!r.ok)return alert(await r.text());
 let a=document.createElement('a');a.href=URL.createObjectURL(await r.blob());a.download='screenshot.png';a.click();
 setTimeout(()=>URL.revokeObjectURL(a.href),1000);}
sound.onclick=async()=>{if(!audio){audio=new (window.AudioContext||window.webkitAudioContext)();
 gain=audio.createGain();gain.connect(audio.destination);gain.gain.value=0;}
 await audio.resume();gain.gain.value=1-gain.gain.value;sound.textContent=gain.gain.value?'Mute sound':'Enable sound';};
function draw(f){const lines=f.lines;
 if((lines===240||lines===272)&&canvas.height!==lines)canvas.height=lines;
 const rows=Math.min(lines,canvas.height);if(!rows)return;
 let im=ctx.createImageData(384,rows);
 for(let i=0,j=0;i<384*rows;i++){let c=f.colours[i]*3;
 im.data[j++]=palette[c];im.data[j++]=palette[c+1];im.data[j++]=palette[c+2];im.data[j++]=255;}
 ctx.putImageData(im,0,0);}
function newStream(){for(const s of playing)s.stop();playing.clear();history=new Int16Array(0);next=0;
 frames.length=waiting.length=0;}
function play(d){let v=new DataView(d.buffer,d.byteOffset),rate=v.getUint32(0,true),missing=next?v.getUint32(5,true):0;   // nothing is missing before the first sound
 if(rate!==playedRate){history=new Int16Array(0);playedRate=rate;}
 let pcm=new Int16Array((d.length-9)/2);for(let i=0;i<pcm.length;i++)pcm[i]=v.getInt16(9+2*i,true);
 // Only what is played can go on in a later gap.
 if(!audio||!gain.gain.value){history=new Int16Array(0);return;}
 let when=pcm.length?playTime(next,audio.currentTime,missing/rate,pcm.length/2/rate):null;if(!when)return;
 let filled=fillGap(history,missing,pcm,rate);
 let all=new Int16Array(filled.gap.length+filled.next.length);all.set(filled.gap);all.set(filled.next,filled.gap.length);
 if(when.skip)history=new Int16Array(0);
 let heard=all.subarray(2*Math.round(when.skip*rate)),kept=new Int16Array(history.length+heard.length);
 kept.set(history);kept.set(heard,history.length);
 history=kept.slice(Math.max(0,kept.length-rate/5));
 // The output stays stereo; a mono block has the same samples on both sides.
 let b=audio.createBuffer(2,all.length/2,rate);
 for(let c=0;c<2;c++){let a=b.getChannelData(c);for(let i=0;i<a.length;i++)a[i]=all[2*i+c]/32768;}
 let s=audio.createBufferSource();s.buffer=b;s.connect(gain);playing.add(s);s.onended=()=>playing.delete(s);
 s.start(when.at,when.skip);next=when.next;}
function handle(k,d){
 if(k===80)palette=d;
 if(k===70){let colours=new Uint8Array(d.length*2);
  for(let i=0;i<colours.length;i++)colours[i]=(d[i>>1]>>(4*(i&1)))&15;queue(frames,{lines:d.length/192,colours});}
 if(k===67){queue(waiting,{lines:d[0]|d[1]<<8,code:d.slice(2)});decodeNext();}
 if(k===65)play(d);
 if(k===88)newStream();
 if(k===83){let [i,f,v,a,m,shown]=JSON.parse(new TextDecoder().decode(d));
 stats.textContent=i+' | '+f+' fps received, '+shown+' drawn | Video '+v[0]+' Mbit/s, '+v[1]+' lost | Audio '+a[0]+' Mbit/s, '+a[1]+' lost'
  +(m?' | '+m:'');}}
(async()=>{let reader=(await fetch('/records')).body.getReader(), pending=new Uint8Array(0);
 for(;;){let {value,done}=await reader.read();if(done)break;
 let d=new Uint8Array(pending.length+value.length);d.set(pending);d.set(value,pending.length);
 let v=new DataView(d.buffer),p=0;while(p+4<=d.length){let n=v.getUint32(p,true);if(p+4+n>d.length)break;
 handle(d[p+4],d.slice(p+5,p+4+n));p+=4+n;}pending=d.slice(p);}
 stats.textContent='Disconnected';})().catch(e=>stats.textContent='Disconnected: '+e);
</script>"""

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("host")
    p.add_argument("--interface", choices=("ethernet", "wifi"), default="ethernet")
    p.add_argument("--channel-mode", choices=("auto", "stereo", "mono"), help="Wi-Fi sound, default auto")
    p.add_argument("--frame-interval", type=int, choices=range(1, 256), metavar="N")
    p.add_argument("--sample-rate", type=int, choices=(48000, 24000), help="Wi-Fi sound, default 48000. 24000 with stereo is closer to the "
                   "Ethernet sound than 48000 with mono, at about the same data rate")
    for kind, port in (("video", 11000), ("audio", 11001), ("http", 0)):
        p.add_argument("--" + kind + "-port", type=int, default=port, help="default {}{}".format(
            port, "" if kind == "http" else "; the starts that follow use the ports 10 to 90 above"))
    for flag in ("no-audio", "no-browser"):
        p.add_argument("--" + flag, action="store_true")
    for flag in ("local-ip", "screenshot"):
        p.add_argument("--" + flag)
    p.add_argument("--password", default=os.environ.get("U64_PASS"), help="default: the environment variable U64_PASS")
    args = p.parse_args()
    if not all(0 <= port <= 65445 for port in (args.video_port, args.audio_port)):
        p.error("A stream port must be from 0 to 65445")
    for name in ("SIGTERM", "SIGHUP", "SIGBREAK"):
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), signal.default_int_handler)
    try:
        if args.screenshot:
            path = Path(args.screenshot)
            if path.suffix.lower() not in (".png", ".raw"):
                p.error("Screenshot file must end in .png or .raw")
            path.write_bytes(screenshot(args, path.suffix.lower()[1:]))
            return
        client = Client(args)
        try:
            with ThreadingHTTPServer(("127.0.0.1", args.http_port), Handler) as server:
                server.client = client
                client.switch(args.interface)
                threading.Thread(target=server.serve_forever, daemon=True).start()
                url = "http://127.0.0.1:{}".format(server.server_port)
                print(url, flush=True)
                if not args.no_browser:
                    webbrowser.open(url)
                try:
                    while True:
                        client.receive()
                finally:
                    server.shutdown()
        finally:
            with client.lock:
                client.closed = True
                client.stop()
                for sock in client.sockets:
                    sock.close()
    except KeyboardInterrupt:
        pass
    except FAILED as exc:
        p.exit(1, reason(exc) + "\n")

if __name__ == "__main__":
    main()
