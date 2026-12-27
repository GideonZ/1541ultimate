"""Receivers for the Wi-Fi video and audio streams and for the wired streams.

A receiver is two parts. `VideoReceiver` and `AudioReceiver` are pure: they take
datagrams and arrival times and keep statistics, so a host test feeds them
recorded or synthetic packets without a socket. `UdpReceiver` is the thread that
binds a UDP port and feeds one of them.

Wire formats, little endian, as the device sends them:

The formats are those of doc/stream_formats.md.

Video. A 12 byte header: packet number, frame number (the VIC frame counter), a line field, 384,
a line count, 4 bits per pixel and the encoding.

Over the wired port the encoding is 0, the line field is the first line of the packet (bit 15 marks
the last packet of a picture) and two pixels share a byte, the left one in the low nibble.

Over Wi-Fi the encoding is 2. A picture is coded as one piece and cut into packets of 1,440 code
bytes; the line field is the number of the packet within the picture (bit 15 marks the last one),
and the line count of the last packet is half the number of lines of the picture. The receiver keeps
the code and decodes it when the pixels are read.

A palette packet is 60 bytes with 239 as its line field and encoding 1.

Sound over Wi-Fi is packed without loss: a block of 8 ms in one packet or two, with a block number.
Wired sound is 2 bytes of packet number and 192 stereo pairs of 16 bit samples, 770 bytes.
"""

from __future__ import annotations

import concurrent.futures
import contextlib
import multiprocessing
import os
import socket
import struct
import sys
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
ENCODING_CONTEXT = 2
PICTURE_PAYLOAD = 1440          # code bytes of a full Wi-Fi video packet
PAL_LINES = 272
MAX_PICTURE_CODE = PIXELS_PER_LINE * PAL_LINES * 4 * 2 + 4
NTSC_LINES = 240
HEIGHTS = (NTSC_LINES, PAL_LINES)
LAST_PACKET_FLAG = 0x8000
LINE_MASK = 0x7FFF

PALETTE_LINE = 239
PALETTE_PACKET_BYTES = VIDEO_HEADER_BYTES + 48
# Bytes 6..11 of a palette packet: 384 pixels, one line, 4 bits, encoding 1.
PALETTE_FORMAT = bytes([0x80, 0x01, 1, 4, 1, 0])

SOUND_HEADER_BYTES = 4
SOUND_PAIRS = 384               # of a block at 48 kHz, half of it at 24 kHz
SOUND_FULL = 1424               # a packet with this many complete bytes ends after an even number of pairs
SOUND_PACKET_LIMIT = 1440
BLOCKS_AHEAD = 250              # a step of up to this many blocks is the next block or a gap
BLOCKS_BEHIND = 16              # a packet of up to this many blocks back is late
SOUND_STRAIGHT_1 = 0x02
SOUND_MONO = 0x04
SOUND_HALF_RATE = 0x08
WIRED_AUDIO_PACKET_BYTES = 770
WIRED_AUDIO_FRAMES = 192

COUNTER_MODULUS = 0x10000
COUNTER_HALF = 0x8000

# After a pause the packets that the sender still held arrive first, then the first number after the
# lost ones. A loss counted later than this after a pause has another cause.
LOSS_AFTER_PAUSE_S = 1.0
PAUSE_S = 0.1   # a wait for the next packet that counts as a pause
FRAME_RESUME_S = 6.0   # longer than 255 frames at 50 Hz

# Frames that may be part-assembled at once. A frame whose last packet was lost
# never completes, so older ones are retired as partial when this is exceeded.
FRAMES_IN_FLIGHT = 4


class StreamFormatError(Failure):
    """A datagram that is not a packet of the stream it arrived on."""


# ------------------------------------------------------------------ pictures --


def _rotate(value: int, by: int) -> int:
    return (value << by | value >> (12 - by)) & 4095


_FIRST_TABLE = [value ^ _rotate(value, 1) ^ _rotate(value, 9) for value in range(4096)]
_SECOND_TABLE = [value ^ _rotate(value, 3) ^ _rotate(value, 11) for value in range(4096)]


def _start_percent(above: int, left: int, node: int) -> int:
    """The start value of an unused entry: the bit of the colour above, or left, while the bits before agree with it."""
    bit_index = 4 - node.bit_length()
    a = (16 | above) >> (bit_index + 1) == node
    b = (16 | left) >> (bit_index + 1) == node
    i = above >> bit_index & 1
    j = left >> bit_index & 1
    if a and b and i != j:
        return 300 if i else 212
    if a:
        return 480 if i else 32
    if b:
        return 480 if j else 32
    return 256


# By above, left and node.
START_PERCENT = [_start_percent(k >> 8, k >> 4 & 15, k & 15) if k & 15 else 256 for k in range(4096)]
_AFTER_ONE = [p if p == 511 else p + ((511 - p >> 3) or 1) for p in range(512)]
_AFTER_ZERO = [p if p == 1 else p - ((p >> 3) or 1) for p in range(512)]


def decode_picture(code: bytes, lines: int = PAL_LINES) -> tuple[bytes, int]:
    """The first `lines` lines of a coded picture, one colour number per byte, and how many of them are
    certainly right. The second number is smaller than `lines` when `code` is cut off."""
    start = START_PERCENT
    first = [256] * 4096
    second = [256] * 4096
    end = len(code)
    padded = bytes(code) + bytes(3)
    value = int.from_bytes(padded[:3], "big")
    at = 3
    span = 0xFFFFFF
    out = bytearray()
    above = bytes(PIXELS_PER_LINE + 2)
    right = 0
    for y in range(lines):
        line = bytearray(PIXELS_PER_LINE + 2)
        left = 0
        for x in range(1, PIXELS_PER_LINE + 1):
            n = above[x]
            context = left | n << 4
            i = _FIRST_TABLE[context | above[x - 1] << 8]
            j = _SECOND_TABLE[context | above[x + 1] << 8]
            by_colours = n << 8 | left << 4
            node = 1
            for _ in (0, 1, 2, 3):
                p = first[i ^ node]
                q = second[j ^ node]
                if p == 256:
                    p = start[by_colours | node]
                if q == 256:
                    q = start[by_colours | node]
                bound = (span >> 9) * (p + q >> 1)
                if value < bound:
                    span = bound
                    first[i ^ node] = _AFTER_ONE[p]
                    second[j ^ node] = _AFTER_ONE[q]
                    node = node << 1 | 1
                else:
                    value -= bound
                    span -= bound
                    first[i ^ node] = _AFTER_ZERO[p]
                    second[j ^ node] = _AFTER_ZERO[q]
                    node <<= 1
                while span < 65536:
                    value = value << 8 | (code[at] if at < end else 0)
                    at += 1
                    span <<= 8
            left = node & 15
            line[x] = left
        out += line[1:PIXELS_PER_LINE + 1]
        above = line
        if at <= end:
            right = y + 1
    return bytes(out), right


def pack_indices(indices: bytes) -> bytes:
    """Two pixels per byte, the left one in the low nibble."""
    return bytes(a | b << 4 for a, b in zip(indices[0::2], indices[1::2], strict=True))


# --------------------------------------------------------------------- sound --


def decode_sound(data: bytes) -> tuple[int, list[tuple[int, int]], bool]:
    """One Wi-Fi sound packet of format 0: the first pair it holds, its sample pairs and whether it is mono."""
    size_of_packet = len(data)
    if not SOUND_HEADER_BYTES < size_of_packet <= SOUND_PACKET_LIMIT:
        raise StreamFormatError(f"Wi-Fi sound packet of {size_of_packet} bytes")
    flags = data[2]
    if flags >> 4 or flags & (SOUND_MONO | SOUND_STRAIGHT_1) == SOUND_MONO | SOUND_STRAIGHT_1:
        raise StreamFormatError(f"Wi-Fi sound packet has format byte {flags:#04x}")
    mono = bool(flags & SOUND_MONO)
    size = SOUND_PAIRS // 2 if flags & SOUND_HALF_RATE else SOUND_PAIRS
    first = 2 * data[3]
    if first and (first >= size or flags & (SOUND_MONO | SOUND_HALF_RATE)):
        raise StreamFormatError(f"Wi-Fi sound packet starts at pair {first} of {size}")
    channels = (0,) if mono else (0, 1)
    before = [0, 0]
    difference = [0, 0]
    mean = [1024, 1024]
    body = data[SOUND_HEADER_BYTES:]
    held = 0            # bits not yet used, the next one lowest
    count = 0
    at = 0
    out = []
    limit = 8 * (SOUND_FULL - SOUND_HEADER_BYTES)
    for i in range(size - first):
        values = [0, 0]
        for c in channels:
            if count < 32:
                chunk = body[at:at + 8]
                held |= int.from_bytes(chunk, "little") << count
                count += 8 * len(chunk)
                at += len(chunk)
            k = (mean[c] >> 4).bit_length()
            q = (~held & (held + 1)).bit_length() - 1   # the ones before the first zero
            if q < 8:
                used = q + 1 + k
                u = q << k | (held >> (q + 1)) & ((1 << k) - 1)
            else:
                used = 28
                u = (held >> 8) & 0xFFFFF
            if used > count:
                raise StreamFormatError(f"Wi-Fi sound packet ends at pair {first + i}")
            held >>= used
            count -= used
            error = -(u >> 1) - 1 if u & 1 else u >> 1
            d = error + difference[c] if flags >> c & 1 and i >= 2 else error
            before[c] += d
            difference[c] = d
            mean[c] += u - (mean[c] >> 3)
            values[c] = before[c]
        out.append((values[0], values[0]) if mono else (values[0], values[0] + values[1]))
        if i & 1 and 8 * at - count >= limit:
            break
    if first + len(out) != size and (first or flags & (SOUND_MONO | SOUND_HALF_RATE)):
        raise StreamFormatError("only stereo at 48 kHz is divided, and into two packets")
    end = SOUND_HEADER_BYTES + (8 * at - count + 7) // 8
    if end == WIRED_AUDIO_PACKET_BYTES and data[-1] == 0:
        end += 1        # one more byte of 0, because this length is that of wired sound
    if end != size_of_packet or size_of_packet == WIRED_AUDIO_PACKET_BYTES:
        raise StreamFormatError(f"Wi-Fi sound packet of {size_of_packet} bytes does not end after its "
                                f"{len(out)} pairs")
    if any(not -32768 <= sample <= 32767 for pair in out for sample in pair):
        raise StreamFormatError("Wi-Fi sound packet decodes to a sample outside 16 bits")
    return first, out, mono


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
    pixels: bytes = b""     # encoding 0: lines * 192 bytes, two pixels per byte
    index: int = 0          # encoding 2: number of the packet within its picture
    code: bytes = b""       # encoding 2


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
    """Whether `data` has the size of a palette packet and 239 as its whole line field.

    The flag bit is part of the field. A coded video packet with index 239 and no flag would be a full
    one, of 1,452 bytes.
    """
    return len(data) == PALETTE_PACKET_BYTES and int.from_bytes(data[4:6], "little") == PALETTE_LINE


def parse_video_packet(data: bytes) -> VideoPacket:
    if len(data) <= VIDEO_HEADER_BYTES:
        raise StreamFormatError(f"video packet of {len(data)} bytes holds no picture data")
    number, frame, line_field, width, lines, bpp, encoding = struct.unpack_from("<HHHHBBH", data)
    if width != PIXELS_PER_LINE or bpp != 4:
        raise StreamFormatError(f"video packet is {width} pixels at {bpp} bits, expected "
                                f"{PIXELS_PER_LINE} at 4")
    body = data[VIDEO_HEADER_BYTES:]
    position = line_field & LINE_MASK
    last = bool(line_field & LAST_PACKET_FLAG)
    if encoding == ENCODING_CONTEXT:
        if len(body) > PICTURE_PAYLOAD or (not last and len(body) != PICTURE_PAYLOAD):
            raise StreamFormatError(f"coded video packet {position} holds {len(body)} bytes of code")
        if position * PICTURE_PAYLOAD + len(body) > MAX_PICTURE_CODE:
            raise StreamFormatError(f"coded video packet {position} exceeds the picture size limit")
        if last and lines > PAL_LINES // 2:
            raise StreamFormatError(f"coded picture of {2 * lines} lines")
        return VideoPacket(number, frame, 0, last, 2 * lines if last else 0, encoding, len(data),
                           index=position, code=bytes(body))
    if encoding != ENCODING_RAW:
        raise StreamFormatError(f"video packet has encoding {encoding}")
    if lines < 1 or position + lines > PAL_LINES:
        raise StreamFormatError(f"video packet covers {lines} lines from line {position}")
    if len(body) != lines * BYTES_PER_LINE:
        raise StreamFormatError(f"uncoded video packet holds {len(body)} bytes for {lines} "
                                f"lines, expected {lines * BYTES_PER_LINE}")
    return VideoPacket(number, frame, position, last, lines, encoding, len(data), pixels=bytes(body))


@dataclass(frozen=True)
class AudioPacket:
    number: int             # over Wi-Fi the block number
    format: int             # byte 2 over Wi-Fi, 0 wired
    rate_hz: int            # nominal; the real rate follows the clock of the VIC
    channels: int
    wire_bytes: int
    samples: tuple[int, ...]  # interleaved left right
    mono: bool = False
    first: int = 0          # first pair of the block in this packet
    block: int = 0          # pairs of the block, 0 wired
    unknown: bool = False   # a sound format that this receiver does not know


def parse_wifi_audio_packet(data: bytes) -> AudioPacket:
    if not SOUND_HEADER_BYTES < len(data) <= SOUND_PACKET_LIMIT or len(data) == WIRED_AUDIO_PACKET_BYTES:
        raise StreamFormatError(f"Wi-Fi sound packet of {len(data)} bytes")
    number, flags = struct.unpack_from("<HB", data)
    if flags >> 4:
        # Only the block number and the format of such a packet have a known meaning.
        return AudioPacket(number, flags, 0, 2, len(data), (), unknown=True)
    first, pairs, mono = decode_sound(data)
    half = bool(flags & SOUND_HALF_RATE)
    return AudioPacket(number, flags, 24000 if half else 48000, 2, len(data),
                       tuple(sample for pair in pairs for sample in pair), mono, first,
                       SOUND_PAIRS // 2 if half else SOUND_PAIRS)


def parse_wired_audio_packet(data: bytes) -> AudioPacket:
    if len(data) != WIRED_AUDIO_PACKET_BYTES:
        raise StreamFormatError(f"wired audio packet is {len(data)} bytes, expected "
                                f"{WIRED_AUDIO_PACKET_BYTES}")
    number = int.from_bytes(data[:2], "little")
    return AudioPacket(number, 0, 48000, 2, len(data),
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

    def lose(self, number: int) -> None:
        """Record that a part of what carries `number` is missing."""
        self.missing += 1
        self.gap_events += 1
        self.largest_gap = max(self.largest_gap, 1)
        if len(self.gaps) < MAX_GAPS:
            self.gaps.append((number, 1))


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
    """One picture: the lines of a wired stream, or the code of a Wi-Fi stream."""

    number: int
    first_seen: float
    last_seen: float = 0.0
    height: int | None = None
    lines: dict[int, bytes] = field(default_factory=dict)
    packets: int = 0
    index: int = 0  # position in the unwrapped frame numbers of the stream
    chunks: dict[int, bytes] = field(default_factory=dict)
    last_index: int | None = None
    pixels: bytes | None = None     # colour numbers of a coded picture, once decoded

    @property
    def coded(self) -> bool:
        return bool(self.chunks)

    @property
    def complete(self) -> bool:
        if self.coded:
            return self.last_index is not None and all(i in self.chunks for i in range(self.last_index + 1))
        return self.height is not None and len(self.lines) == self.height

    @property
    def code(self) -> bytes:
        """The code up to the first missing packet."""
        pieces = []
        while len(pieces) in self.chunks:
            pieces.append(self.chunks[len(pieces)])
        return b"".join(pieces)

    def missing_lines(self) -> list[int]:
        """The lines that did not arrive of a wired picture."""
        if self.height is None or self.coded:
            return []
        return [line for line in range(self.height) if line not in self.lines]

    def right_lines(self) -> int:
        """How many lines from the top a coded picture with a lost packet still gives."""
        return decode_picture(self.code, PAL_LINES if self.height is None else self.height)[1]

    @property
    def packed(self) -> bytes:
        """Two pixels per byte, left pixel in the low nibble; whole frame only."""
        if not self.complete:
            raise Failure(f"frame {self.number} is not complete")
        if self.coded:
            return pack_indices(self.indices)
        return b"".join(self.lines[line] for line in range(self.height))

    @property
    def indices(self) -> bytes:
        """One colour index per byte."""
        if not self.coded:
            return unpack_indices(self.packed)
        if not self.complete:
            raise Failure(f"frame {self.number} is not complete")
        if self.pixels is None:
            self.pixels = decode_picture(self.code, self.height)[0]
        return self.pixels


def _decode_job(job: tuple[bytes, int]) -> bytes:
    return decode_picture(*job)[0]


def decode_frames(frames: Iterable[Frame], processes: int | None = None) -> None:
    """Decode the coded pictures of a recording in several processes; equal ones once."""
    waiting: dict[tuple[bytes, int], list[Frame]] = {}
    for frame in frames:
        if frame.coded and frame.pixels is None and frame.complete:
            waiting.setdefault((frame.code, frame.height), []).append(frame)
    if len(waiting) < 2:
        for job, same in waiting.items():
            pixels = _decode_job(job)
            for frame in same:
                frame.pixels = pixels
        return
    processes = min(processes or os.cpu_count() or 1, len(waiting))
    # Not "fork": the receivers have threads running.
    context = multiprocessing.get_context("forkserver")
    with concurrent.futures.ProcessPoolExecutor(processes, mp_context=context) as pool:
        for job, pixels in zip(waiting, pool.map(_decode_job, waiting), strict=True):
            for frame in waiting[job]:
                frame.pixels = pixels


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
    unexplained_missing: int = 0   # missing packets that did not follow a pause of the radio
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
    # Sums over the complete frames of arrival time, frame number, time squared and time times number.
    sum_time: float = 0.0
    sum_frame: float = 0.0
    sum_time_time: float = 0.0
    sum_time_frame: float = 0.0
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
        """VIC frames a second that the frame numbers count: 50 or 60 whatever number of frames the stream
        carried. It is the slope of number over arrival time through all complete frames, so that a few
        packets the radio held back hardly move it."""
        spread = self.frames_complete * self.sum_time_time - self.sum_time ** 2
        if self.frames_complete < 2 or spread <= 0:
            return 0.0
        return (self.frames_complete * self.sum_time_frame - self.sum_time * self.sum_frame) / spread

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
        self._keep = keep_frames
        self._last_new_frame: int | None = None
        self._unwrapped = 0
        self._zero_picture: tuple[int, int] | None = None
        self._last_complete_at: float | None = None
        self._last_at: float | None = None
        self._resumed_at: float | None = None
        self._window_gap = 0.0
        self._canvas = bytearray(PAL_LINES * BYTES_PER_LINE)
        self._not_drawn: list[Frame] = []     # coded pictures that the canvas does not show yet
        self._partial: Frame | None = None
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
        pause = 0 if self._last_at is None else now - self._last_at
        if pause > PAUSE_S:
            self._resumed_at = now
        self._last_at = now
        step = 1 if self._last_new_frame is None else (packet.frame - self._last_new_frame) % COUNTER_MODULUS
        if pause > FRAME_RESUME_S and (step == 0 or step >= COUNTER_HALF):
            for frame in self._flight.values():
                self._retire(frame)
            self._flight.clear()
            self._recent.pop(packet.frame, None)
            self._zero_picture = None
            self._last_new_frame = None
            self._unwrapped += 1
            stats.sequence.last = None
            step = 1
        missing = stats.sequence.missing
        zero_picture = packet.last and packet.index == packet.lines == 0
        repeats_frame = step == 0 and zero_picture and self._zero_picture != (packet.frame, packet.number)
        if (packet.encoding == ENCODING_CONTEXT and packet.number == packet.index
                and (0 < step < COUNTER_HALF or repeats_frame)
                and stats.sequence.last is not None and stats.sequence.last < COUNTER_MODULUS - 8):
            stats.sequence.last = COUNTER_MODULUS - 1
        stats.sequence.note(packet.number)
        if self._resumed_at is None or now - self._resumed_at > LOSS_AFTER_PAUSE_S:
            stats.unexplained_missing += stats.sequence.missing - missing
        stats.encodings[packet.encoding] += 1
        if packet.encoding == ENCODING_CONTEXT:
            if zero_picture:
                if step >= COUNTER_HALF:
                    return
                zero = packet.frame, packet.number
                if zero != self._zero_picture:
                    stats.frames_ended_early += 1
                    self._zero_picture = zero
                return
            if self._zero_picture is not None and packet.frame == self._zero_picture[0]:
                packet_step = (packet.number - self._zero_picture[1]) % COUNTER_MODULUS
                if packet_step < COUNTER_HALF:
                    return
        frame = self._flight.get(packet.frame)
        if frame is None:
            if step == 0 or step >= COUNTER_HALF:
                return  # the frame has closed, or is late
            frame = Frame(packet.frame, now)
            self._flight[packet.frame] = frame
            self._new_frame_number(packet.frame, step)
            frame.index = self._unwrapped
            while len(self._flight) > FRAMES_IN_FLIGHT:
                self._retire(self._flight.popitem(last=False)[1])
        frame.packets += 1
        frame.last_seen = now
        if packet.encoding == ENCODING_CONTEXT:
            if (packet.last and frame.last_index is not None
                    and (packet.index, packet.lines) != (frame.last_index, frame.height)):
                raise StreamFormatError(f"frame {packet.frame} has a conflicting last packet")
            if packet.index in frame.chunks:
                return
            if frame.last_index is not None and packet.index > frame.last_index:
                raise StreamFormatError(f"frame {packet.frame} has packet {packet.index} after its last")
            frame.chunks[packet.index] = packet.code
            if packet.last:
                frame.last_index, frame.height = packet.index, packet.lines
                # What arrived before the last packet with a higher number is no part of the picture.
                for index in [i for i in frame.chunks if i > packet.index]:
                    del frame.chunks[index]
                    stats.malformed += 1
                    if len(stats.errors) < MAX_ERROR_TEXTS:
                        stats.errors.append(f"frame {packet.frame} has packet {index} after its last")
        else:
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
                self._canvas[line * BYTES_PER_LINE:(line + 1) * BYTES_PER_LINE] = data
            if frame.height is not None and max(frame.lines) >= frame.height:
                raise StreamFormatError(f"frame {packet.frame} has a line past its end at "
                                        f"{frame.height}")
        if frame.complete:
            del self._flight[packet.frame]
            # Older pictures still in flight lost a packet. They are drawn before this one, which is newer.
            for number in list(self._flight):
                if 0 < ((frame.number - number) & (COUNTER_MODULUS - 1)) < COUNTER_HALF:
                    self._retire(self._flight.pop(number))
            if frame.coded and frame.height not in HEIGHTS:
                # The device could not store all lines of this picture.
                stats.frames_ended_early += 1
                self._draw(frame)
                return
            self._complete(frame, now)

    def _draw(self, frame: Frame) -> None:
        if frame.complete:
            height = self.canvas_height or (frame.height if frame.height in HEIGHTS else PAL_LINES)
            self._not_drawn = [old for old in self._not_drawn
                               if (height if old.height is None else old.height) > frame.height]
        self._not_drawn.append(frame)
        if len(self._not_drawn) > FRAMES_IN_FLIGHT:
            # Complete pictures have decreasing heights and keep the lower lines.
            for index, old in enumerate(self._not_drawn):
                if not old.complete:
                    del self._not_drawn[index]
                    break

    def _paint(self, frame: Frame) -> None:
        lines = (self.canvas_height or PAL_LINES) if frame.height is None else frame.height
        pixels, right = decode_picture(frame.code, lines)
        if frame.complete:
            right = lines
        self._canvas[:right * BYTES_PER_LINE] = pack_indices(pixels[:right * PIXELS_PER_LINE])

    @property
    def canvas(self) -> bytearray:
        """The picture a viewer would show, two pixels per byte. A line that did not arrive keeps its old
        content."""
        with self._lock:
            waiting = [frame for frame in self._flight.values() if frame.coded][-1:]
            for frame in [*self._not_drawn, *waiting]:
                self._paint(frame)
            self._not_drawn = []
            return self._canvas

    def open_frames(self) -> int:
        """Pictures of which some packets have arrived and that are neither complete nor given up."""
        with self._lock:
            return len(self._flight)

    def partial_frame(self) -> Frame | None:
        """The newest picture with packets missing, still open or given up."""
        with self._lock:
            return next(reversed(self._flight.values())) if self._flight else self._partial

    def _new_frame_number(self, number: int, step: int) -> None:
        stats = self._stats
        if self._last_new_frame is not None:
            stats.frames_skipped += step - 1
            stats.min_step = step if stats.min_step is None else min(stats.min_step, step)
            stats.max_step = step if stats.max_step is None else max(stats.max_step, step)
            self._unwrapped += step
        self._last_new_frame = number
        self._zero_picture = None

    def _complete(self, frame: Frame, now: float) -> None:
        stats = self._stats
        if frame.coded:
            self._draw(frame)
        stats.frames_complete += 1
        stats.heights[frame.height] += 1
        self.canvas_height = frame.height
        if stats.first_complete_time is None:
            stats.first_complete_time = now
            stats.first_complete_frame = frame.index
        stats.last_complete_time = now
        stats.last_complete_frame = frame.index
        time_s = now - stats.first_complete_time
        number = frame.index - stats.first_complete_frame
        stats.sum_time += time_s
        stats.sum_frame += number
        stats.sum_time_time += time_s * time_s
        stats.sum_time_frame += time_s * number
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
        if self.on_frame is not None:
            self.on_frame(frame)

    def _retire(self, frame: Frame) -> None:
        self._stats.frames_partial += 1
        self._partial = frame
        if frame.coded:
            self._draw(frame)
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
    unknown_format: int = 0        # Wi-Fi packets of a sound format that is not known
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
    def block_rate(self) -> float:
        """Blocks a second over Wi-Fi, where a block is one or two packets."""
        if self.sequence.received < 2 or self.last_time == self.first_time:
            return 0.0
        return (self.sequence.received - 1) / (self.last_time - self.first_time)

    @property
    def mono_packets(self) -> int:
        return sum(count for flags, count in self.formats.items() if flags & SOUND_MONO)


class AudioReceiver:
    """Counts audio packets and, when asked, keeps the decoded samples.

    `kind` is "wifi" or "wired". Samples are kept as interleaved stereo 16 bit values, up to
    `keep_samples` pairs over Wi-Fi (values wired). What a lost Wi-Fi packet held is silence, so that
    everything after it keeps its place.
    """

    def __init__(self, kind: str = "wifi", keep_samples: int = 0,
                 late_after_s: float = PAUSE_S) -> None:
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
        self._keep = 2 * keep_samples if kind == "wifi" else keep_samples
        self.samples = array("h")
        self.rate_hz: int | None = None
        self.mono = False           # of the newest Wi-Fi packet
        self._block = 0             # pairs of a block
        self._filled = 0            # pairs of the newest block that are in place
        self.tap: Callable[[bytes, float], None] | None = None

    @property
    def mono_samples(self) -> array:
        """The mean of both sides of the kept samples."""
        with self._lock:
            return array("h", ((left + right) >> 1 for left, right in
                               zip(self.samples[0::2], self.samples[1::2], strict=True)))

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
            if self._last_at is not None:
                gap = now - self._last_at
                stats.max_interarrival_s = max(stats.max_interarrival_s, gap)
                self._window_gap = max(self._window_gap, gap)
                if gap > self.late_after_s:
                    stats.late_packets += 1
                    stats.paused_s += gap
                    self._resumed_at = now
            self._last_at = now
            stats.formats[packet.format] += 1
            stalled = self._resumed_at is not None and now - self._resumed_at <= LOSS_AFTER_PAUSE_S
            missing = stats.sequence.missing
            if self.kind == "wifi":
                self._sound(packet)
            else:
                stats.sequence.note(packet.number)
                self.rate_hz = packet.rate_hz
                self._keep_samples(packet.samples)
            if not stalled:
                stats.unexplained_missing += stats.sequence.missing - missing

    def _sound(self, packet: AudioPacket) -> None:
        """Put a Wi-Fi packet in its place, with silence for what is missing before it."""
        sequence = self._stats.sequence
        if packet.unknown:
            self._stats.unknown_format += 1
        size = packet.block or self._block or SOUND_PAIRS
        pairs = len(packet.samples) // 2
        if (packet.number == sequence.last and packet.first and packet.first == self._filled < self._block
                and (packet.block, packet.mono) == (self._block, self.mono)):
            self._filled += pairs   # the second packet of a divided block
            self._keep_samples(packet.samples)
            return
        if sequence.last is not None:
            step = (packet.number - sequence.last) % COUNTER_MODULUS
            if BLOCKS_AHEAD < step < COUNTER_MODULUS - BLOCKS_BEHIND:
                # The stream has started again, or was away too long to fill: nothing is missing.
                sequence.last, self._block, self._filled = None, 0, 0
        previous, open_pairs = sequence.last, self._block - self._filled
        late = sequence.reordered
        skipped = sequence.note(packet.number)
        if sequence.reordered != late:
            return
        if previous is not None and open_pairs > 0:
            sequence.lose(previous)
            self._silence(open_pairs)
        self._silence(skipped * size)
        if packet.first:
            sequence.lose(packet.number)
            self._silence(packet.first)
        self._block = size
        if packet.unknown:
            self._silence(size)
            self._filled = size
            return
        self.rate_hz, self.mono = packet.rate_hz, packet.mono
        self._filled = packet.first + pairs
        self._keep_samples(packet.samples)

    def _keep_samples(self, samples) -> None:
        stats = self._stats
        stats.samples += len(samples)
        stats.sum_squares += float(sum(value * value for value in samples))
        if samples:
            stats.peak = max(stats.peak, *map(abs, samples))
        if len(self.samples) < self._keep:
            self.samples.extend(samples[:self._keep - len(self.samples)])

    def _silence(self, pairs: int) -> None:
        room = self._keep - len(self.samples)
        if room > 0 and pairs > 0:
            self.samples.extend(bytes(min(room, 2 * pairs)))

    def begin_measurement(self) -> float:
        with self._lock:
            self._stats = AudioStats()
            self._block = self._filled = 0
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


# Of Linux; the socket module has no names for them.
SO_TIMESTAMPNS, SO_RXQ_OVFL = 35, 40
SWITCH_S = 0.0001
TIMESPEC = struct.Struct("@ll")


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
        self.overflowed = 0         # datagrams this computer dropped, because the thread read too slowly
        self._accept = accept
        self._stop = threading.Event()
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, self.BUFFER_BYTES)
        self._sock.bind(("", port))
        if group is not None and is_multicast(group):
            self._sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP,
                                  socket.inet_aton(group) + socket.inet_aton("0.0.0.0"))
        self.stamp_arrivals()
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

    def stamp_arrivals(self) -> None:
        """Let the kernel note when each datagram arrives: the thread may read it much later on a busy host."""
        self._sock.settimeout(0.1)
        with contextlib.suppress(OSError):          # Linux only; elsewhere the time of reading is used
            self._sock.setsockopt(socket.SOL_SOCKET, SO_TIMESTAMPNS, 1)
            self._sock.setsockopt(socket.SOL_SOCKET, SO_RXQ_OVFL, 1)

    def _arrival(self, ancillary: list) -> float:
        now, clock = time.monotonic(), time.time()
        for level, kind, data in ancillary:
            if level == socket.SOL_SOCKET and kind == SO_RXQ_OVFL and len(data) == 4:
                self.overflowed = int.from_bytes(data, sys.byteorder)
            elif level == socket.SOL_SOCKET and kind == SO_TIMESTAMPNS and len(data) >= TIMESPEC.size:
                seconds, nanoseconds = TIMESPEC.unpack_from(data)
                now -= max(0.0, clock - seconds - nanoseconds / 1e9)
        return now

    def _run(self) -> None:
        while not self._stop.is_set():
            try:
                data, ancillary, _flags, sender = self._sock.recvmsg(
                    2048, socket.CMSG_SPACE(TIMESPEC.size) + socket.CMSG_SPACE(4))
            except TimeoutError:
                continue
            except OSError:
                return
            now = self._arrival(ancillary)
            if not self._accepts(sender[0]):
                self.foreign += 1
                continue
            if data == self.ADDRESS_PROBE:
                self.address_probes += 1
                continue
            self.sink.feed(data, now, f"{sender[0]}:{sender[1]}")

    def start(self) -> UdpReceiver:
        # A computing thread keeps Python's lock for this long, once for each datagram: 5 ms by default, which
        # is too long for the 4,000 datagrams a second of the wired video.
        sys.setswitchinterval(min(sys.getswitchinterval(), SWITCH_S))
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
