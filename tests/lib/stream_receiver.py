"""Receivers for the Wi-Fi video and audio streams and for the wired streams.

A receiver is two parts. `VideoReceiver` and `AudioReceiver` are pure: they take
datagrams and arrival times and keep statistics, so a host test feeds them
recorded or synthetic packets without a socket. `UdpReceiver` is the thread that
binds a UDP port and feeds one of them.

Wire formats, little endian, as the device sends them:

Video, Wi-Fi and wired. 12 byte header, then pixels, two per byte with the left
pixel in the low nibble.

    0-1  packet number, counts from 0 at stream start, 16 bits
    2-3  frame number, the VIC frame counter; a gap is a frame that was skipped
    4-5  first line of the packet; bit 15 marks the last packet of a frame
    6-7  pixels per line, 384
    8    lines in the packet: 1..255 coded, 4 uncoded; 0 in an end packet (below)
    9    bits per pixel, 4
    10-11 encoding: 1 PackBits, 0 not coded
    12.. pixels

A frame that the device ended early closes with an end packet:
the bare 12 byte header with 0 lines, the last-packet flag set, and the number
of lines that arrived as its first line. The receiver counts such a frame as
ended early; it is neither complete nor malformed.

A coded packet holds whole lines and decodes by itself, so a lost packet loses
only its own lines. PackBits is the TIFF form: a count byte n (signed) of 0..127
copies the next n+1 bytes, -1..-127 repeats the next byte 1-n times, -128 is not
used. A run never crosses a packet.

A palette packet is 60 bytes: generation at 0-1, line 239 at 4-5 with the flag
bit clear, and the same header fields as a video packet with one line, 4 bits
per pixel and encoding 1; bytes 12..59 are 16 RGB triples. A packet of 60 bytes
whose whole first-line field is 239 is a palette packet. A coded packet that
holds line 239 alone ends its frame, so its field is 0x80EF and it is video.

Audio over Wi-Fi: packet number (2 bytes), format (bit 0 mu-law, bit 2 half
rate), a zero byte, then 192 mono samples, 384 bytes of 16 bit or 192 bytes of
G.711 mu-law. Wired audio is 2 bytes of packet number and 192 stereo frames of
16 bit samples, 770 bytes.
"""

from __future__ import annotations

import socket
import struct
import threading
import time
from array import array
from collections import Counter, OrderedDict
from collections.abc import Callable, Iterable
from dataclasses import dataclass, field

from report import Failure

PIXELS_PER_LINE = 384
BYTES_PER_LINE = PIXELS_PER_LINE // 2
VIDEO_HEADER_BYTES = 12
ENCODING_RAW = 0
ENCODING_PACKBITS = 1
PAL_LINES = 272
NTSC_LINES = 240
HEIGHTS = (NTSC_LINES, PAL_LINES)
LAST_PACKET_FLAG = 0x8000
LINE_MASK = 0x7FFF

PALETTE_LINE = 239
PALETTE_PACKET_BYTES = VIDEO_HEADER_BYTES + 48
# Bytes 6..11 of a palette packet: 384 pixels, one line, 4 bits, encoding 1.
PALETTE_FORMAT = bytes([0x80, 0x01, 1, 4, 1, 0])

WIFI_AUDIO_HEADER_BYTES = 4
WIFI_AUDIO_SAMPLES = 192
WIFI_AUDIO_PCM_BYTES = WIFI_AUDIO_SAMPLES * 2
WIFI_AUDIO_MULAW_BYTES = WIFI_AUDIO_SAMPLES
AUDIO_FORMAT_MULAW = 0x01
AUDIO_FORMAT_HALF_RATE = 0x04
WIRED_AUDIO_PACKET_BYTES = 770
WIRED_AUDIO_FRAMES = 192

WIFI_AUDIO_PACKET_SIZES = (WIFI_AUDIO_HEADER_BYTES + WIFI_AUDIO_PCM_BYTES,
                           WIFI_AUDIO_HEADER_BYTES + WIFI_AUDIO_MULAW_BYTES)

COUNTER_MODULUS = 0x10000
COUNTER_HALF = 0x8000

# After a pause the packets that the sender still held arrive first, then the first number after the
# lost ones. A loss counted later than this after a pause has another cause.
LOSS_AFTER_PAUSE_S = 1.0

# Frames that may be part-assembled at once. A frame whose last packet was lost
# never completes, so older ones are retired as partial when this is exceeded.
FRAMES_IN_FLIGHT = 4


class StreamFormatError(Failure):
    """A datagram that is not a packet of the stream it arrived on."""


# ------------------------------------------------------------------ PackBits --


def packbits_decode(data: bytes, expected: int | None = None) -> bytes:
    """Decode one PackBits run sequence; `expected` is the decoded length.

    A count byte of -128, a literal or run that reaches past the end of `data`
    and a decoded length other than `expected` all raise, because each means the
    packet is damaged or was coded by something other than the device.
    """
    out = bytearray()
    size = len(data)
    index = 0
    while index < size:
        count = data[index]
        index += 1
        if count < 128:
            end = index + count + 1
            if end > size:
                raise StreamFormatError(f"PackBits literal of {count + 1} bytes runs past the "
                                        f"end of the packet at byte {index - 1}")
            out += data[index:end]
            index = end
        elif count == 128:
            raise StreamFormatError(f"PackBits count -128 at byte {index - 1}")
        else:
            if index >= size:
                raise StreamFormatError("PackBits run has no byte to repeat")
            out += data[index:index + 1] * (257 - count)
            index += 1
        if expected is not None and len(out) > expected:
            raise StreamFormatError(f"PackBits data decode to more than {expected} bytes")
    if expected is not None and len(out) != expected:
        raise StreamFormatError(f"PackBits data decode to {len(out)} bytes, expected {expected}")
    return bytes(out)


# ------------------------------------------------------------------- mu-law --


def mulaw_decode_byte(byte: int) -> int:
    """One G.711 mu-law byte as a 16 bit sample (ITU-T G.711 decoder)."""
    inverted = ~byte & 0xFF
    exponent = (inverted >> 4) & 7
    magnitude = ((((inverted & 0x0F) << 3) + 0x84) << exponent) - 0x84
    return -magnitude if inverted & 0x80 else magnitude


MULAW_TABLE = tuple(mulaw_decode_byte(value) for value in range(256))


def mulaw_decode(data: bytes) -> list[int]:
    return [MULAW_TABLE[value] for value in data]


# ------------------------------------------------------------------- packets --


@dataclass(frozen=True)
class VideoPacket:
    number: int
    frame: int
    first_line: int
    last: bool
    lines: int
    encoding: int
    wire_bytes: int
    pixels: bytes  # decoded: lines * 192 bytes, two pixels per byte


@dataclass(frozen=True)
class PalettePacket:
    generation: int
    colours: tuple[tuple[int, int, int], ...]


def parse_palette_packet(data: bytes) -> PalettePacket:
    if len(data) != PALETTE_PACKET_BYTES:
        raise StreamFormatError(f"palette packet is {len(data)} bytes, expected "
                                f"{PALETTE_PACKET_BYTES}")
    if int.from_bytes(data[4:6], "little") != PALETTE_LINE or data[6:12] != PALETTE_FORMAT:
        raise StreamFormatError(f"palette packet header {data[:12].hex()} is not "
                                f"line {PALETTE_LINE} with format {PALETTE_FORMAT.hex()}")
    rgb = data[12:]
    return PalettePacket(int.from_bytes(data[:2], "little"),
                         tuple((rgb[i], rgb[i + 1], rgb[i + 2]) for i in range(0, 48, 3)))


def is_palette_datagram(data: bytes) -> bool:
    """Whether `data` has the size of a palette packet and 239 as its whole first-line field.

    The flag bit is part of the field, so the last packet of an NTSC picture
    when it holds line 239 alone (field 0x80EF) is a video packet. A video packet
    that does not end its frame is filled with far more than 48 coded bytes, so
    a 60 byte packet with field 239 and no flag cannot be one.
    """
    return len(data) == PALETTE_PACKET_BYTES and int.from_bytes(data[4:6], "little") == PALETTE_LINE


def parse_video_packet(data: bytes) -> VideoPacket:
    if len(data) < VIDEO_HEADER_BYTES:
        raise StreamFormatError(f"video packet of {len(data)} bytes is shorter than its header")
    number, frame, line_field, width, lines, bpp, encoding = struct.unpack_from("<HHHHBBH", data)
    if width != PIXELS_PER_LINE or bpp != 4:
        raise StreamFormatError(f"video packet is {width} pixels at {bpp} bits, expected "
                                f"{PIXELS_PER_LINE} at 4")
    if lines < 1 or len(data) == VIDEO_HEADER_BYTES:
        if lines == 0 and len(data) == VIDEO_HEADER_BYTES and line_field & LAST_PACKET_FLAG:
            return VideoPacket(number, frame, line_field & LINE_MASK, True, 0, encoding,
                               len(data), b"")
        raise StreamFormatError(f"video packet of {len(data)} bytes with {lines} lines is not an "
                                f"end packet (12 bytes, 0 lines, last-packet flag)")
    first_line = line_field & LINE_MASK
    if first_line + lines > PAL_LINES:
        raise StreamFormatError(f"video packet covers lines {first_line}..{first_line + lines - 1}, "
                                f"past the {PAL_LINES} of a PAL picture")
    body = data[VIDEO_HEADER_BYTES:]
    if encoding == ENCODING_PACKBITS:
        pixels = packbits_decode(body, lines * BYTES_PER_LINE)
    elif encoding == ENCODING_RAW:
        if len(body) != lines * BYTES_PER_LINE:
            raise StreamFormatError(f"uncoded video packet holds {len(body)} bytes for {lines} "
                                    f"lines, expected {lines * BYTES_PER_LINE}")
        pixels = bytes(body)
    else:
        raise StreamFormatError(f"video packet has encoding {encoding}")
    return VideoPacket(number, frame, first_line, bool(line_field & LAST_PACKET_FLAG), lines,
                       encoding, len(data), pixels)


@dataclass(frozen=True)
class AudioPacket:
    number: int
    format: int
    rate_hz: int  # nominal; the wired rate is the VIC clock derived 48 kHz
    mulaw: bool
    channels: int
    wire_bytes: int
    samples: tuple[int, ...]  # mono, or interleaved left right for wired


def parse_wifi_audio_packet(data: bytes) -> AudioPacket:
    if len(data) not in WIFI_AUDIO_PACKET_SIZES:
        raise StreamFormatError(f"Wi-Fi audio packet is {len(data)} bytes, expected one of "
                                f"{WIFI_AUDIO_PACKET_SIZES}")
    number, fmt, zero = struct.unpack_from("<HBB", data)
    if zero != 0:
        raise StreamFormatError(f"Wi-Fi audio packet byte 3 is {zero}, expected 0")
    if fmt & ~(AUDIO_FORMAT_MULAW | AUDIO_FORMAT_HALF_RATE):
        raise StreamFormatError(f"Wi-Fi audio packet has format bits {fmt:#04x}")
    mulaw = bool(fmt & AUDIO_FORMAT_MULAW)
    body = data[WIFI_AUDIO_HEADER_BYTES:]
    if len(body) != (WIFI_AUDIO_MULAW_BYTES if mulaw else WIFI_AUDIO_PCM_BYTES):
        raise StreamFormatError(f"Wi-Fi audio packet of {len(data)} bytes does not fit format "
                                f"{fmt:#04x}")
    samples = tuple(mulaw_decode(body)) if mulaw else struct.unpack(f"<{WIFI_AUDIO_SAMPLES}h", body)
    return AudioPacket(number, fmt, 24000 if fmt & AUDIO_FORMAT_HALF_RATE else 48000, mulaw, 1,
                       len(data), samples)


def parse_wired_audio_packet(data: bytes) -> AudioPacket:
    if len(data) != WIRED_AUDIO_PACKET_BYTES:
        raise StreamFormatError(f"wired audio packet is {len(data)} bytes, expected "
                                f"{WIRED_AUDIO_PACKET_BYTES}")
    number = int.from_bytes(data[:2], "little")
    return AudioPacket(number, 0, 48000, False, 2, len(data),
                       struct.unpack(f"<{WIRED_AUDIO_FRAMES * 2}h", data[2:]))


# ---------------------------------------------------------- sequence numbers --


MAX_GAPS = 100


@dataclass
class SequenceStats:
    """Gaps in a 16 bit packet number, counted the way a receiver sees them."""

    received: int = 0
    missing: int = 0       # packets that never arrived
    gap_events: int = 0    # runs of missing packets
    largest_gap: int = 0
    reordered: int = 0     # a number at or before the last one: late or repeated
    first: int | None = None  # the number of the first packet seen
    gaps: list[tuple[int, int]] = field(default_factory=list)  # first missing number and length, the first MAX_GAPS
    last: int | None = None   # the number of the last packet seen

    def note(self, number: int) -> int:
        """Record `number`; returns how many packets the step skipped."""
        self.received += 1
        skipped = 0
        if self.first is None:
            self.first = number
        if self.last is not None:
            step = (number - self.last) & (COUNTER_MODULUS - 1)
            if step == 0 or step >= COUNTER_HALF:
                self.reordered += 1
                return 0
            if step > 1:
                skipped = step - 1
                self.missing += skipped
                self.gap_events += 1
                self.largest_gap = max(self.largest_gap, skipped)
                if len(self.gaps) < MAX_GAPS:
                    self.gaps.append(((self.last + 1) & (COUNTER_MODULUS - 1), skipped))
        self.last = number
        return skipped


def link_rate(stats) -> tuple[float, float]:
    """Packets a second and Mbit/s of UDP payload that arrived, of the statistics of either stream."""
    if stats.datagrams < 2 or stats.last_time == stats.first_time:
        return 0.0, 0.0
    packets = (stats.datagrams - 1) / (stats.last_time - stats.first_time)
    return packets, packets * stats.octets / stats.datagrams * 8 / 1e6


def rate_text(stats) -> str:
    return "{:.0f} packets/s, {:.2f} Mbit/s".format(*link_rate(stats))


# --------------------------------------------------------------------- video --


@dataclass
class Frame:
    """One picture, assembled line by line from the packets that arrived."""

    number: int
    first_seen: float
    last_seen: float = 0.0
    height: int | None = None
    lines: dict[int, bytes] = field(default_factory=dict)
    packets: int = 0
    index: int = 0  # position in the unwrapped frame numbers of the stream

    @property
    def complete(self) -> bool:
        return self.height is not None and len(self.lines) == self.height

    def missing_lines(self) -> list[int]:
        if self.height is None:
            return []
        return [line for line in range(self.height) if line not in self.lines]

    @property
    def packed(self) -> bytes:
        """Two pixels per byte, left pixel in the low nibble; whole frame only."""
        if not self.complete:
            raise Failure(f"frame {self.number} is not complete")
        return b"".join(self.lines[line] for line in range(self.height))

    @property
    def indices(self) -> bytes:
        """One colour index per byte."""
        return unpack_indices(self.packed)


def unpack_indices(packed: bytes) -> bytes:
    """Colour indices from two-per-byte pixels, left pixel in the low nibble."""
    out = bytearray(len(packed) * 2)
    out[0::2] = bytes(value & 0x0F for value in packed)
    out[1::2] = bytes(value >> 4 for value in packed)
    return bytes(out)


@dataclass
class VideoStats:
    datagrams: int = 0
    octets: int = 0
    malformed: int = 0
    first_time: float | None = None
    last_time: float | None = None
    sequence: SequenceStats = field(default_factory=SequenceStats)
    frames_complete: int = 0
    frames_partial: int = 0
    lines_lost: int = 0
    frames_skipped: int = 0        # frame numbers that never appeared between two seen
    frames_ended_early: int = 0    # frames the device ended early, closed by an end packet
    min_step: int | None = None    # smallest distance between two frame numbers seen
    max_step: int | None = None
    first_complete_time: float | None = None
    last_complete_time: float | None = None
    first_complete_frame: int | None = None   # frame number, unwrapped
    last_complete_frame: int | None = None
    max_frame_gap_s: float = 0.0   # longest time between two complete frames
    palette_packets: int = 0
    palette_generations: list[int] = field(default_factory=list)
    encodings: Counter = field(default_factory=Counter)
    packet_sizes: Counter = field(default_factory=Counter)
    senders: set = field(default_factory=set)
    heights: Counter = field(default_factory=Counter)
    errors: list[str] = field(default_factory=list)

    @property
    def fps(self) -> float:
        """Complete frames a second, from their arrival times."""
        if self.frames_complete < 2 or self.last_complete_time == self.first_complete_time:
            return 0.0
        return (self.frames_complete - 1) / (self.last_complete_time - self.first_complete_time)

    @property
    def vic_rate(self) -> float:
        """VIC frames a second that went by, from the frame numbers and the arrival
        times: 50 or 60 whatever number of frames the stream carried."""
        if (self.frames_complete < 2 or self.last_complete_time == self.first_complete_time
                or self.first_complete_frame is None):
            return 0.0
        return ((self.last_complete_frame - self.first_complete_frame)
                / (self.last_complete_time - self.first_complete_time))

    @property
    def vic_share(self) -> float:
        """Complete frames as a share of the VIC frames from the first to the last of them.
        It comes from the frame numbers alone, so the time a packet takes does not enter it."""
        if self.frames_complete < 2:
            return 0.0
        return self.frames_complete / (self.last_complete_frame - self.first_complete_frame + 1)

    @property
    def packet_loss(self) -> float:
        total = self.sequence.received + self.sequence.missing
        return self.sequence.missing / total if total else 0.0


MAX_ERROR_TEXTS = 8


class VideoReceiver:
    """Assembles frames from video datagrams and keeps the statistics of a stream.

    `canvas` is the picture a viewer would show: every packet overwrites its own
    lines, so a lost packet leaves the previous content of those lines.
    """

    def __init__(self, keep_frames: int = 8, keep_times: bool = True) -> None:
        self._lock = threading.Lock()
        self._stats = VideoStats()
        self._flight: OrderedDict[int, Frame] = OrderedDict()
        self._recent: OrderedDict[int, Frame] = OrderedDict()
        self._ended: set[int] = set()
        self._keep = keep_frames
        self._last_new_frame: int | None = None
        self._unwrapped = 0
        self._last_complete_at: float | None = None
        self._window_gap = 0.0
        self.canvas = bytearray(PAL_LINES * BYTES_PER_LINE)
        self.canvas_height = 0
        self.keep_times = keep_times
        self.frame_times = array("d")
        self.frame_numbers = array("q")
        self.palettes: dict[int, tuple[float, tuple[tuple[int, int, int], ...]]] = {}
        self.latest_palette: PalettePacket | None = None
        self.on_frame: Callable[[Frame], None] | None = None
        # Called with every datagram, for a checker that wants the raw packets.
        self.tap: Callable[[bytes, float], None] | None = None

    # -- input --

    def feed(self, data: bytes, now: float, sender: str | None = None) -> None:
        if self.tap is not None:
            self.tap(data, now)
        with self._lock:
            stats = self._stats
            stats.datagrams += 1
            stats.octets += len(data)
            stats.packet_sizes[len(data)] += 1
            if sender is not None:
                stats.senders.add(sender)
            if stats.first_time is None:
                stats.first_time = now
            stats.last_time = now
            try:
                if is_palette_datagram(data):
                    self._palette(parse_palette_packet(data), now)
                else:
                    self._video(parse_video_packet(data), now)
            except StreamFormatError as exc:
                stats.malformed += 1
                if len(stats.errors) < MAX_ERROR_TEXTS:
                    stats.errors.append(str(exc))

    def _palette(self, packet: PalettePacket, now: float) -> None:
        stats = self._stats
        stats.palette_packets += 1
        self.latest_palette = packet
        if packet.generation not in self.palettes:
            self.palettes[packet.generation] = (now, packet.colours)
            stats.palette_generations.append(packet.generation)

    def _video(self, packet: VideoPacket, now: float) -> None:
        stats = self._stats
        stats.sequence.note(packet.number)
        stats.encodings[packet.encoding] += 1
        frame = self._flight.get(packet.frame)
        if frame is None:
            if packet.frame in self._recent or packet.frame in self._ended:
                return  # the frame has already closed
            frame = Frame(packet.frame, now)
            self._flight[packet.frame] = frame
            self._new_frame_number(packet.frame)
            frame.index = self._unwrapped
            while len(self._flight) > FRAMES_IN_FLIGHT:
                self._retire(self._flight.popitem(last=False)[1])
        frame.packets += 1
        frame.last_seen = now
        if packet.lines == 0:
            # The capture of this frame ended early: no more lines will come, and the
            # frame is not a picture of the standard's height.
            stats.frames_ended_early += 1
            self._ended.add(packet.frame)
            del self._flight[packet.frame]
            return
        if packet.last:
            height = packet.first_line + packet.lines
            if frame.height is not None and frame.height != height:
                raise StreamFormatError(f"frame {packet.frame} ends at line {height}, "
                                        f"earlier at {frame.height}")
            frame.height = height
        for index in range(packet.lines):
            line = packet.first_line + index
            data = packet.pixels[index * BYTES_PER_LINE:(index + 1) * BYTES_PER_LINE]
            frame.lines[line] = data
            self.canvas[line * BYTES_PER_LINE:(line + 1) * BYTES_PER_LINE] = data
        if frame.height is not None and max(frame.lines) >= frame.height:
            raise StreamFormatError(f"frame {packet.frame} has a line past its end at "
                                    f"{frame.height}")
        if frame.complete:
            del self._flight[packet.frame]
            self._complete(frame, now)

    def _new_frame_number(self, number: int) -> None:
        stats = self._stats
        if self._last_new_frame is not None:
            step = (number - self._last_new_frame) & (COUNTER_MODULUS - 1)
            if 0 < step < COUNTER_HALF:
                stats.frames_skipped += step - 1
                stats.min_step = step if stats.min_step is None else min(stats.min_step, step)
                stats.max_step = step if stats.max_step is None else max(stats.max_step, step)
                self._unwrapped += step
                for ended in list(self._ended):
                    if ((number - ended) & (COUNTER_MODULUS - 1)) >= COUNTER_HALF:
                        self._ended.remove(ended)
            else:
                return  # an older frame arriving late: not a new step
        self._last_new_frame = number

    def _complete(self, frame: Frame, now: float) -> None:
        stats = self._stats
        stats.frames_complete += 1
        stats.heights[frame.height] += 1
        self.canvas_height = frame.height
        if stats.first_complete_time is None:
            stats.first_complete_time = now
            stats.first_complete_frame = frame.index
        stats.last_complete_time = now
        stats.last_complete_frame = frame.index
        if self._last_complete_at is not None:
            gap = now - self._last_complete_at
            stats.max_frame_gap_s = max(stats.max_frame_gap_s, gap)
            self._window_gap = max(self._window_gap, gap)
        self._last_complete_at = now
        if self.keep_times:
            self.frame_times.append(now)
            self.frame_numbers.append(frame.index)
        self._recent[frame.number] = frame
        while len(self._recent) > self._keep:
            self._recent.popitem(last=False)
        # Frames older than this one that are still part-assembled lost a packet.
        for number in list(self._flight):
            if 0 < ((frame.number - number) & (COUNTER_MODULUS - 1)) < COUNTER_HALF:
                self._retire(self._flight.pop(number))
        if self.on_frame is not None:
            self.on_frame(frame)

    def _retire(self, frame: Frame) -> None:
        self._stats.frames_partial += 1
        self._ended.add(frame.number)  # a late packet must not reopen it
        if frame.height is not None:
            self._stats.lines_lost += len(frame.missing_lines())

    # -- output --

    def ends_open(self) -> bool:
        """Whether the newest frame still lacks its last packet. Once the stream has stopped, that packet
        is lost, and no gap in the packet numbers shows it."""
        with self._lock:
            return bool(self._flight) and next(reversed(self._flight.values())).height is None

    def snapshot(self) -> VideoStats:
        """A copy of the statistics so far."""
        with self._lock:
            stats = self._stats
            copy = VideoStats(**{name: getattr(stats, name) for name in stats.__dataclass_fields__})
            copy.sequence = SequenceStats(**{name: getattr(stats.sequence, name)
                                             for name in ("received", "missing", "gap_events",
                                                          "largest_gap", "reordered", "first", "last")},
                                          gaps=list(stats.sequence.gaps))
            copy.palette_generations = list(stats.palette_generations)
            copy.encodings = Counter(stats.encodings)
            copy.packet_sizes = Counter(stats.packet_sizes)
            copy.senders = set(stats.senders)
            copy.heights = Counter(stats.heights)
            copy.errors = list(stats.errors)
            return copy

    def frames(self) -> list[Frame]:
        """The most recent complete frames, oldest first."""
        with self._lock:
            return list(self._recent.values())

    def pop_window_gap(self) -> float:
        """The longest time between two complete frames since the last call."""
        with self._lock:
            gap, self._window_gap = self._window_gap, 0.0
            return gap

    def frame_times_between(self, start: float, end: float) -> list[float]:
        with self._lock:
            return [t for t in self.frame_times if start <= t <= end]


# --------------------------------------------------------------------- audio --


@dataclass
class AudioStats:
    datagrams: int = 0
    octets: int = 0
    malformed: int = 0
    first_time: float | None = None
    last_time: float | None = None
    sequence: SequenceStats = field(default_factory=SequenceStats)
    samples: int = 0
    sum_squares: float = 0.0
    peak: int = 0
    max_interarrival_s: float = 0.0
    late_packets: int = 0          # arrivals later than `late_after_s` after the one before
    paused_s: float = 0.0          # sum of those waits
    unexplained_missing: int = 0   # missing packets that did not follow such a wait
    formats: Counter = field(default_factory=Counter)
    packet_sizes: Counter = field(default_factory=Counter)
    senders: set = field(default_factory=set)
    errors: list[str] = field(default_factory=list)

    @property
    def rms(self) -> float:
        return (self.sum_squares / self.samples) ** 0.5 if self.samples else 0.0

    @property
    def packet_loss(self) -> float:
        total = self.sequence.received + self.sequence.missing
        return self.sequence.missing / total if total else 0.0

    @property
    def packet_rate(self) -> float:
        if self.datagrams < 2 or self.last_time == self.first_time:
            return 0.0
        return (self.datagrams - 1) / (self.last_time - self.first_time)


class AudioReceiver:
    """Counts audio packets and, when asked, keeps the decoded samples.

    `kind` is "wifi" or "wired". Samples are kept as 16 bit values, mono for
    Wi-Fi and interleaved stereo for wired, up to `keep_samples` of them.
    """

    def __init__(self, kind: str = "wifi", keep_samples: int = 0,
                 late_after_s: float = 0.1) -> None:
        if kind not in ("wifi", "wired"):
            raise ValueError(f"unknown audio kind {kind!r}")
        self.kind = kind
        self.late_after_s = late_after_s
        self._parse = parse_wifi_audio_packet if kind == "wifi" else parse_wired_audio_packet
        self._lock = threading.Lock()
        self._stats = AudioStats()
        self._last_at: float | None = None
        self._resumed_at: float | None = None  # when the last pause ended
        self._measurement_start: float | None = None
        self._window_gap = 0.0
        self._keep = keep_samples
        self.samples = array("h")
        self.rate_hz: int | None = None
        self.mulaw = False
        self.tap: Callable[[bytes, float], None] | None = None

    def feed(self, data: bytes, now: float, sender: str | None = None) -> None:
        if self.tap is not None:
            self.tap(data, now)
        with self._lock:
            stats = self._stats
            stats.datagrams += 1
            stats.octets += len(data)
            stats.packet_sizes[len(data)] += 1
            if sender is not None:
                stats.senders.add(sender)
            if stats.first_time is None:
                stats.first_time = now
            stats.last_time = now
            try:
                packet = self._parse(data)
            except StreamFormatError as exc:
                stats.malformed += 1
                if len(stats.errors) < MAX_ERROR_TEXTS:
                    stats.errors.append(str(exc))
                return
            skipped = stats.sequence.note(packet.number)
            stats.formats[packet.format] += 1
            self.rate_hz = packet.rate_hz
            self.mulaw = packet.mulaw
            if self._last_at is not None:
                gap = now - self._last_at
                stats.max_interarrival_s = max(stats.max_interarrival_s, gap)
                self._window_gap = max(self._window_gap, gap)
                if gap > self.late_after_s:
                    stats.late_packets += 1
                    stats.paused_s += gap
                    self._resumed_at = now
            if skipped and (self._resumed_at is None or now - self._resumed_at > LOSS_AFTER_PAUSE_S):
                stats.unexplained_missing += skipped
            self._last_at = now
            stats.samples += len(packet.samples)
            stats.sum_squares += float(sum(value * value for value in packet.samples))
            stats.peak = max(stats.peak, *map(abs, packet.samples))
            if len(self.samples) < self._keep:
                self.samples.extend(packet.samples[:self._keep - len(self.samples)])

    def begin_measurement(self) -> float:
        with self._lock:
            self._stats = AudioStats()
            self._last_at = self._resumed_at = None
            self._window_gap = 0.0
            self._measurement_start = time.monotonic()
            return self._measurement_start

    def snapshot(self, end: float | None = None) -> AudioStats:
        with self._lock:
            stats = self._stats
            copy = AudioStats(**{name: getattr(stats, name) for name in stats.__dataclass_fields__})
            copy.sequence = SequenceStats(**{name: getattr(stats.sequence, name)
                                             for name in ("received", "missing", "gap_events",
                                                          "largest_gap", "reordered", "first", "last")},
                                          gaps=list(stats.sequence.gaps))
            copy.formats = Counter(stats.formats)
            copy.packet_sizes = Counter(stats.packet_sizes)
            copy.senders = set(stats.senders)
            copy.errors = list(stats.errors)
            if self._measurement_start is not None and end is not None:
                first = stats.first_time if stats.first_time is not None else end
                last = self._last_at if self._last_at is not None else self._measurement_start
                copy.max_interarrival_s = max(copy.max_interarrival_s, first - self._measurement_start,
                                              end - last)
            return copy

    def pop_window_gap(self) -> float:
        """The longest time between two packets since the last call."""
        with self._lock:
            gap, self._window_gap = self._window_gap, 0.0
            return gap


# -------------------------------------------------------------------- socket --


def is_multicast(address: str) -> bool:
    """Whether `address` is in 224.0.0.0/4. A stand-in device may stream to a unicast
    address in place of the group."""
    try:
        return 224 <= int(address.split(".", 1)[0]) <= 239
    except ValueError:
        return False


class UdpReceiver:
    """A UDP port, read by a thread that feeds a `VideoReceiver` or `AudioReceiver`.

    `group` joins a multicast group (an address that is not one is only bound to). `accept` limits the senders counted, by
    address; what is refused is counted in `foreign`. With neither, the port takes
    unicast from anywhere. The senders a receiver reports are "address:port".

    A stream start to a unicast address first sends one datagram of two zero bytes, which makes
    the device resolve that address. It is no stream packet: it is counted in `address_probes`.
    """

    ADDRESS_PROBE = bytes(2)

    BUFFER_BYTES = 4 * 1024 * 1024

    def __init__(self, sink: VideoReceiver | AudioReceiver, port: int = 0,
                 group: str | None = None, accept: Iterable[str] | Callable[[str], bool] | None = None,
                 name: str = "receiver") -> None:
        self.sink = sink
        self.group = group
        self.name = name
        self.foreign = 0
        self.address_probes = 0
        self._accept = accept
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, self.BUFFER_BYTES)
        self._sock.bind(("", port))
        if group is not None and is_multicast(group):
            self._sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                                  socket.inet_aton(group) + socket.inet_aton("0.0.0.0"))
        self._sock.settimeout(0.1)
        self._thread = threading.Thread(target=self._run, name=name, daemon=True)

    @property
    def port(self) -> int:
        return self._sock.getsockname()[1]

    def _accepts(self, address: str) -> bool:
        if self._accept is None:
            return True
        if callable(self._accept):
            return bool(self._accept(address))
        return address in self._accept

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                data, sender = self._sock.recvfrom(2048)
            except TimeoutError:
                continue
            except OSError:
                return
            now = time.monotonic()
            if not self._accepts(sender[0]):
                self.foreign += 1
                continue
            if data == self.ADDRESS_PROBE:
                self.address_probes += 1
                continue
            self.sink.feed(data, now, f"{sender[0]}:{sender[1]}")

    def start(self) -> UdpReceiver:
        self._thread.start()
        return self

    def stop(self) -> None:
        self._stop.set()
        if self._thread.is_alive():
            self._thread.join(timeout=2.0)
        self._sock.close()

    def __enter__(self) -> UdpReceiver:
        return self.start()

    def __exit__(self, *_exc) -> None:
        self.stop()


def sender_addresses(senders: Iterable[str]) -> set[str]:
    """The addresses among "address:port" senders."""
    return {sender.rsplit(":", 1)[0] for sender in senders}


def sender_ports(senders: Iterable[str]) -> set[int]:
    return {int(sender.rsplit(":", 1)[1]) for sender in senders}
