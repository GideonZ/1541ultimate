#!/usr/bin/env python3
# Gate check: the stream receiver decodes and counts the Wi-Fi and wired streams.

"""Host tests of tests/lib/stream_receiver.py and screenshot_decode.py, no device.

The Wi-Fi hardware suites trust these two modules for every number they report,
so each property is checked twice: against the module, and against a copy of the
module with one defect built in, which has to fail the same check. A property
that both versions pass measures nothing.
"""

import contextlib
import json
import math
import random
import socket
import struct
import sys
import time
import zlib
import warnings
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import screenshot_decode as shot  # noqa: E402
import wifi_stream as ws  # noqa: E402
import stream_receiver as sr  # noqa: E402
import wifi_load as wl  # noqa: E402
from report import Failure, check, detail, suite_fail, suite_ok  # noqa: E402

NAME = "stream_receiver_test"


# ----------------------------------------------------------- reference side --


def packbits_encode(raw: bytes) -> bytes:
    """A TIFF PackBits encoder, written from the format and not from the decoder.

    Runs of two or more equal bytes become a run, up to 128 long; everything else
    is a literal of up to 128 bytes.
    """
    out = bytearray()
    index = 0
    size = len(raw)
    while index < size:
        run = 1
        while index + run < size and raw[index + run] == raw[index] and run < 128:
            run += 1
        if run >= 2:
            out.append((257 - run) & 0xFF)
            out.append(raw[index])
            index += run
            continue
        end = index + 1
        while end < size and end - index < 128 and not (end + 1 < size and raw[end] == raw[end + 1]):
            end += 1
        out.append(end - index - 1)
        out += raw[index:end]
        index = end
    return bytes(out)


def video_datagram(number, frame, first_line, last, pixels, encoding=sr.ENCODING_PACKBITS):
    lines = len(pixels) // sr.BYTES_PER_LINE
    body = packbits_encode(pixels) if encoding == sr.ENCODING_PACKBITS else pixels
    line_field = first_line | (0x8000 if last else 0)
    return struct.pack("<HHHHBBH", number, frame, line_field, 384, lines, 4, encoding) + body


def picture(height, seed=1):
    """A frame of runs of different lengths, so that coding does something."""
    rng = random.Random(seed)
    out = bytearray()
    while len(out) < height * sr.BYTES_PER_LINE:
        out += bytes([rng.randrange(256)]) * rng.choice((1, 1, 2, 5, 40, 192, 300))
    return bytes(out[:height * sr.BYTES_PER_LINE])


def frame_datagrams(frame, pixels, first_number, lines_per_packet, encoding=sr.ENCODING_PACKBITS):
    height = len(pixels) // sr.BYTES_PER_LINE
    packets = []
    for line in range(0, height, lines_per_packet):
        count = min(lines_per_packet, height - line)
        chunk = pixels[line * sr.BYTES_PER_LINE:(line + count) * sr.BYTES_PER_LINE]
        packets.append(video_datagram((first_number + len(packets)) & 0xFFFF, frame, line,
                                      line + count == height, chunk, encoding))
    return packets


def palette_datagram(generation, colours):
    rgb = b"".join(bytes(colour) for colour in colours)
    return struct.pack("<HHH", generation, 0, 239) + sr.PALETTE_FORMAT + rgb


def wifi_audio(number, samples, mulaw=False, half=True):
    fmt = (sr.AUDIO_FORMAT_MULAW if mulaw else 0) | (sr.AUDIO_FORMAT_HALF_RATE if half else 0)
    body = bytes(samples) if mulaw else struct.pack("<192h", *samples)
    return struct.pack("<HBB", number, fmt, 0) + body


@contextlib.contextmanager
def patched(owner, name, value):
    original = owner.__dict__[name]
    setattr(owner, name, value)
    try:
        yield
    finally:
        setattr(owner, name, original)


def expect(condition, message):
    if not condition:
        raise Failure(message)


def must_fail(label, thunk):
    """The same property against a build with a defect has to raise Failure."""
    try:
        thunk()
    except Failure as exc:
        detail(f"{label}: caught as intended: {exc}")
        return
    raise Failure(f"{label}: the property passed on a defective implementation")


# ----------------------------------------------------------------- PackBits --

EDGE_CASES = {
    "empty": b"",
    "one byte": b"\x07",
    "two equal bytes": b"\x05\x05",
    "128 distinct bytes (one full literal)": bytes(range(128)),
    "129 distinct bytes (literal split)": bytes(range(129)),
    "256 distinct bytes": bytes(range(256)),
    "run of 128": b"\xaa" * 128,
    "run of 129 (run split)": b"\xaa" * 129,
    "run of 130": b"\xaa" * 130,
    "run of 257": b"\xaa" * 257,
    "pair inside a literal": b"\x01\x02\x03\x03\x04\x05",
    "literal then run then literal": bytes(range(10)) + b"\xee" * 9 + bytes(range(50, 60)),
    "run at the end": bytes(range(5)) + b"\x00" * 200,
    "alternating, no runs": bytes([0x01, 0x10] * 100),
}


def prop_round_trip(decode):
    for label, raw in EDGE_CASES.items():
        coded = packbits_encode(raw)
        got = decode(coded, len(raw))
        expect(got == raw, f"{label}: {len(raw)} bytes came back as {len(got)} different bytes")
    rng = random.Random(7)
    for _ in range(200):
        raw = bytes(rng.choice((0, 0, 0, 1, 2, 255)) for _ in range(rng.randrange(0, 600)))
        expect(decode(packbits_encode(raw), len(raw)) == raw, "random data did not round trip")


def decode_run_one_short(data, expected=None):
    """Defect: a run of 1-n bytes decoded as -n."""
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        i += 1
        if c < 128:
            out += data[i:i + c + 1]
            i += c + 1
        else:
            out += data[i:i + 1] * (256 - c)
            i += 1
    return bytes(out)


def decode_literal_one_short(data, expected=None):
    """Defect: a literal of n+1 bytes decoded as n."""
    out = bytearray()
    i = 0
    while i < len(data):
        c = data[i]
        i += 1
        if c < 128:
            out += data[i:i + c]
            i += c + 1
        else:
            out += data[i:i + 1] * (257 - c)
            i += 1
    return bytes(out)


def case_packbits_round_trip():
    prop_round_trip(sr.packbits_decode)
    must_fail("a run one byte short", lambda: prop_round_trip(decode_run_one_short))
    must_fail("a literal one byte short", lambda: prop_round_trip(decode_literal_one_short))
    detail(f"{len(EDGE_CASES)} edge cases and 200 random sequences")


def expect_rejected(label, data, expected=None):
    try:
        sr.packbits_decode(data, expected)
    except sr.StreamFormatError:
        return
    raise Failure(f"{label}: accepted {data.hex()}")


def case_packbits_rejects_damage():
    expect_rejected("count -128", b"\x80\x00")
    expect_rejected("literal past the end", b"\x05abc")
    expect_rejected("run without its byte", b"\xff")
    expect_rejected("more than expected", b"\xfeA", 1)
    expect_rejected("fewer than expected", b"\x00A", 2)
    expect(sr.packbits_decode(b"\x81A") == b"A" * 128, "count -127 is a run of 128")
    expect(sr.packbits_decode(b"\xffA") == b"AA", "count -1 is a run of 2")
    expect(sr.packbits_decode(b"\x00A") == b"A", "count 0 is a literal of 1")
    expect(sr.packbits_decode(b"\x7f" + bytes(128)) == bytes(128), "count 127 is a literal of 128")


def case_no_run_frame_growth():
    # A frame with no run at all is the worst case of the coder: one count byte per 128 bytes, 0.78%.
    pixels = bytes([0x01, 0x10] * (sr.PAL_LINES * sr.BYTES_PER_LINE // 2))
    receiver = sr.VideoReceiver()
    coded = 0
    for index, packet in enumerate(frame_datagrams(0, pixels, 0, 14)):
        coded += len(packet) - sr.VIDEO_HEADER_BYTES
        receiver.feed(packet, index * 0.001)
    growth = coded / len(pixels) - 1
    stats = receiver.snapshot()
    expect(stats.frames_complete == 1 and stats.malformed == 0, f"no-run frame: {stats}")
    expect(0.0077 < growth < 0.0080, f"no-run frame grew by {growth:.4%}, expected about 0.8%")
    expect(receiver.frames()[0].packed == pixels, "no-run frame came back different")
    detail(f"{len(pixels)} bytes coded to {coded}, growth {growth:.3%}")


# ------------------------------------------------------------------ mu-law --

MULAW_POINTS = {0x00: -32124, 0x01: -31100, 0x0F: -16764, 0x10: -15996, 0x7E: -8, 0x7F: 0,
                0x80: 32124, 0x81: 31100, 0xFE: 8, 0xFF: 0, 0xF0: 120, 0xEF: 132}


def prop_mulaw(decode_byte):
    for byte, expected in MULAW_POINTS.items():
        expect(decode_byte(byte) == expected,
               f"mu-law {byte:#04x} decodes to {decode_byte(byte)}, expected {expected}")
    for byte in range(128):  # the two halves mirror each other
        expect(decode_byte(byte) == -decode_byte(byte | 0x80),
               f"mu-law {byte:#04x} and {byte | 0x80:#04x} are not mirror images")
    expect(len({decode_byte(b) for b in range(256)}) == 255, "mu-law has 255 distinct values")


def case_mulaw():
    prop_mulaw(sr.mulaw_decode_byte)
    must_fail("sign inverted", lambda: prop_mulaw(lambda b: -sr.mulaw_decode_byte(b)))
    must_fail("byte not complemented",
              lambda: prop_mulaw(lambda b: sr.mulaw_decode_byte(~b & 0xFF)))
    with warnings.catch_warnings():
        warnings.simplefilter("ignore")
        try:
            import audioop  # noqa: PLC0415 - removed in Python 3.13, so it is optional
        except ImportError:
            audioop = None
    if audioop is not None:
        for byte in range(256):
            reference = struct.unpack("<h", audioop.ulaw2lin(bytes([byte]), 2))[0]
            # audioop works on 14 bit values scaled to 16, so it can differ by 4.
            expect(abs(sr.MULAW_TABLE[byte] - reference) <= 4,
                   f"mu-law {byte:#04x} is {sr.MULAW_TABLE[byte]}, audioop says {reference}")
        detail("also compared with audioop.ulaw2lin on all 256 bytes")
    else:
        detail("audioop is not available; the table points above are the reference")


# ------------------------------------------------------------------- video --


def case_video_frames_and_lines():
    for height in sr.HEIGHTS:
        pixels = picture(height, height)
        for encoding, per_packet in ((sr.ENCODING_PACKBITS, 17), (sr.ENCODING_PACKBITS, 255),
                                     (sr.ENCODING_RAW, 4)):
            receiver = sr.VideoReceiver()
            for index, packet in enumerate(frame_datagrams(3, pixels, 0, per_packet, encoding)):
                receiver.feed(packet, 0.001 * index, "192.0.2.1")
            stats = receiver.snapshot()
            expect(stats.frames_complete == 1 and stats.malformed == 0,
                   f"{height} lines, encoding {encoding}, {per_packet} per packet: {stats}")
            expect(receiver.frames()[0].packed == pixels,
                   f"{height} lines, encoding {encoding}: picture differs")
            expect(stats.heights == {height: 1} and stats.senders == {"192.0.2.1"}, "height or sender")
    pixels = picture(sr.PAL_LINES, 5)
    wired = frame_datagrams(1, pixels, 0, 4, sr.ENCODING_RAW)
    expect(len(wired[0]) == 780 and len(wired) == 68, "a wired PAL frame is 68 packets of 780 bytes")
    detail("PAL and NTSC, coded in 17 and 255 line packets, uncoded in 4 line packets")


def prop_lost_packet(receiver_class):
    pixels = picture(sr.PAL_LINES, 11)
    other = picture(sr.PAL_LINES, 12)
    receiver = receiver_class()
    now = 0.0
    number = 0
    for packet in frame_datagrams(1, pixels, 0, 17):
        receiver.feed(packet, now)
        now += 0.001
        number += 1
    lost = 6
    second = frame_datagrams(2, other, number, 17)
    for index, packet in enumerate(second):
        if index != lost:
            receiver.feed(packet, now)
            now += 0.001
    stats = receiver.snapshot()
    expect(stats.frames_complete == 1, f"a frame with a missing packet completed: {stats.frames_complete}")
    expect(stats.sequence.missing == 1 and stats.sequence.gap_events == 1,
           f"gap not counted: {stats.sequence}")
    first_lost = lost * 17
    for line in range(sr.PAL_LINES):
        got = bytes(receiver.canvas[line * 192:(line + 1) * 192])
        source = pixels if first_lost <= line < first_lost + 17 else other
        expect(got == source[line * 192:(line + 1) * 192],
               f"line {line} of the picture shows the wrong content")
    # The next frame completes and retires the part-assembled one.
    for packet in frame_datagrams(3, pixels, number + 16, 17):
        receiver.feed(packet, now)
        now += 0.001
    stats = receiver.snapshot()
    expect(stats.frames_complete == 2 and stats.frames_partial == 1 and stats.lines_lost == 17,
           f"after the next frame: complete {stats.frames_complete}, partial "
           f"{stats.frames_partial}, lines lost {stats.lines_lost}")


def case_video_lost_packet():
    prop_lost_packet(sr.VideoReceiver)
    mutant = property(lambda self: self.height is not None)
    with patched(sr.Frame, "complete", mutant):
        must_fail("a frame counted whole without its lines", lambda: prop_lost_packet(sr.VideoReceiver))
    detail("only the 17 lines of the lost packet kept old content; the frame was not complete")


def case_video_lost_last_packet():
    receiver = sr.VideoReceiver()
    pixels = picture(sr.NTSC_LINES, 21)
    packets = frame_datagrams(10, pixels, 0, 17)
    for index, packet in enumerate(packets[:-1]):
        receiver.feed(packet, 0.001 * index)
    expect(receiver.snapshot().frames_complete == 0, "a frame without its last packet completed")
    for index, packet in enumerate(frame_datagrams(11, pixels, len(packets), 17)):
        receiver.feed(packet, 1.0 + 0.001 * index)
    stats = receiver.snapshot()
    expect(stats.frames_complete == 1 and stats.frames_partial == 1, f"{stats.frames_complete} complete, "
                                                                   f"{stats.frames_partial} partial")
    expect(stats.lines_lost == 0, "a frame whose end is unknown has no lines counted as lost")


def case_video_rates():
    def run(step, interval_s, count, start=0):
        receiver = sr.VideoReceiver()
        number = 0
        for index in range(count):
            frame = (start + index * step) & 0xFFFF
            for packet in frame_datagrams(frame, bytes(192 * 240), number, 255):
                receiver.feed(packet, index * interval_s)
                number += 1
        return receiver.snapshot()

    every = run(1, 0.02, 50)
    expect(abs(every.fps - 50) < 0.01 and abs(every.vic_rate - 50) < 0.01 and every.frames_skipped == 0,
           f"every frame: fps {every.fps:.2f}, rate {every.vic_rate:.2f}, skipped {every.frames_skipped}")
    fourth = run(4, 0.08, 50)
    expect(abs(fourth.fps - 12.5) < 0.01 and abs(fourth.vic_rate - 50) < 0.01
           and fourth.frames_skipped == 49 * 3 and fourth.min_step == fourth.max_step == 4,
           f"every fourth: fps {fourth.fps:.2f}, rate {fourth.vic_rate:.2f}, "
           f"skipped {fourth.frames_skipped}, steps {fourth.min_step}-{fourth.max_step}")
    expect(every.vic_share == 1 and abs(fourth.vic_share - 50 / 197) < 1e-9,
           f"share of the VIC frames: {every.vic_share:.3f} and {fourth.vic_share:.3f}")
    wrapped = run(1, 0.02, 50, start=0xFFFF - 30)
    expect(abs(wrapped.vic_rate - 50) < 0.01 and wrapped.frames_skipped == 0,
           f"frame numbers across the 16 bit wrap: rate {wrapped.vic_rate:.2f}")
    detail(f"fps {every.fps:.1f}/{fourth.fps:.1f}, VIC rate {every.vic_rate:.1f}/{fourth.vic_rate:.1f}")


def case_video_malformed_is_counted():
    receiver = sr.VideoReceiver()
    good = frame_datagrams(1, picture(240, 3), 0, 17)
    header = bytearray(good[0])
    bad_width = bytes(header[:6]) + struct.pack("<H", 320) + bytes(header[8:])
    bad_encoding = bytes(header[:10]) + struct.pack("<H", 2) + bytes(header[12:])
    cut = good[1][:-30]
    for index, packet in enumerate((bad_width, bad_encoding, cut, b"\x00" * 7, b"")):
        receiver.feed(packet, index)
    stats = receiver.snapshot()
    expect(stats.malformed == 5 and stats.frames_complete == 0 and len(stats.errors) == 5,
           f"malformed packets: {stats.malformed}, errors {stats.errors}")


def end_packet(number, frame, lines_received):
    """The bare header that closes a frame whose capture ended early."""
    return struct.pack("<HHHHBBH", number, frame, lines_received | sr.LAST_PACKET_FLAG,
                       sr.PIXELS_PER_LINE, 0, 4, sr.ENCODING_PACKBITS)


PARSE_VIDEO_PACKET = sr.parse_video_packet


def parse_without_end_packets(data):
    """Defect: a packet with no pixels is malformed."""
    if len(data) <= sr.VIDEO_HEADER_BYTES:
        raise sr.StreamFormatError("video packet has no pixels")
    return PARSE_VIDEO_PACKET(data)


def prop_end_packets():
    pixels = picture(sr.PAL_LINES, 21)
    receiver = sr.VideoReceiver()
    number = 0
    for frame in (1, 2, 3, 4):
        packets = frame_datagrams(frame, pixels, number, 17)
        if frame == 2:   # five packets, 85 lines, then the capture ends
            packets = [*packets[:5], end_packet(number + 5, frame, 85)]
        elif frame == 3:  # the capture ends before the first line
            packets = [end_packet(number, frame, 0)]
        for packet in packets:
            receiver.feed(packet, 0.001 * number)
            number += 1
    stats = receiver.snapshot()
    expect(stats.frames_ended_early == 2 and stats.malformed == 0,
           f"ended early {stats.frames_ended_early}, malformed {stats.malformed}: {stats.errors}")
    expect(stats.frames_complete == 2 and stats.frames_partial == 0 and dict(stats.heights) == {sr.PAL_LINES: 2},
           f"complete {stats.frames_complete}, partial {stats.frames_partial}, heights {dict(stats.heights)}")
    expect(stats.sequence.missing == 0 and stats.frames_skipped == 0,
           f"missing packets {stats.sequence.missing}, frames skipped {stats.frames_skipped}")


def case_video_end_packet():
    prop_end_packets()
    with patched(sr, "parse_video_packet", parse_without_end_packets):
        must_fail("end packets read as malformed", prop_end_packets)
    receiver = sr.VideoReceiver()
    good = end_packet(0, 1, 5)
    no_flag = good[:4] + struct.pack("<H", 5) + good[6:]
    for packet in (no_flag, good + b"\x00", good[:11]):  # no flag, a byte too many, 11 bytes
        receiver.feed(packet, 0.0)
    stats = receiver.snapshot()
    expect(stats.malformed == 3 and stats.frames_ended_early == 0,
           f"damaged end packets: malformed {stats.malformed}, ended early {stats.frames_ended_early}")


def case_late_ended_frame():
    receiver = sr.VideoReceiver()
    pixels = picture(sr.PAL_LINES, 21)
    receiver.feed(end_packet(0, 1, 0), 0.0)
    receiver.feed(frame_datagrams(1, pixels, 1, 17)[0], 0.01)
    for packet in frame_datagrams(2, pixels, 2, 17):
        receiver.feed(packet, 0.02)
    stats = receiver.snapshot()
    expect(stats.frames_ended_early == 1 and stats.frames_partial == 0 and stats.frames_complete == 1,
           f"late ended frame: early {stats.frames_ended_early}, partial {stats.frames_partial}")


def case_late_retired_frame():
    receiver = sr.VideoReceiver()
    pixels = picture(sr.PAL_LINES, 21)
    first = frame_datagrams(1, pixels, 1, 17)
    for packet in first[:-1]:
        receiver.feed(packet, 0.0)
    for packet in frame_datagrams(2, pixels, len(first) + 1, 17):
        receiver.feed(packet, 0.02)
    receiver.feed(first[-1], 0.03)
    # A reopened frame 1 would be retired a second time by the next complete frame.
    for packet in frame_datagrams(3, pixels, 2 * len(first) + 1, 17):
        receiver.feed(packet, 0.04)
    stats = receiver.snapshot()
    expect(stats.frames_partial == 1 and stats.frames_complete == 2,
           f"late packet of a partial frame: partial {stats.frames_partial}, complete {stats.frames_complete}")


def last_line_packet_frame():
    """An NTSC frame whose last packet holds line 239 alone, coded into 48 bytes."""
    last = bytes(((index * 7 + 1) & 0xFF) for index in range(24) for _ in range(8))
    body = picture(sr.NTSC_LINES, 4)[:239 * sr.BYTES_PER_LINE]
    packets = [video_datagram(0, 9, 0, False, body), video_datagram(1, 9, 239, True, last)]
    expect(len(packets[1]) == sr.PALETTE_PACKET_BYTES and packets[1][4:6] == b"\xef\x80",
           "the test packet is not 60 bytes with the field 0x80EF")
    return packets, body + last


def is_palette_ignoring_flag(data):
    """Defect: the flag bit is left out of the first-line field."""
    return len(data) == sr.PALETTE_PACKET_BYTES and (
        int.from_bytes(data[4:6], "little") & sr.LINE_MASK) == sr.PALETTE_LINE


def prop_last_packet_at_palette_line():
    packets, pixels = last_line_packet_frame()
    receiver = sr.VideoReceiver()
    for index, packet in enumerate(packets):
        receiver.feed(packet, 0.001 * index)
    stats = receiver.snapshot()
    expect(stats.palette_packets == 0 and stats.malformed == 0 and stats.frames_complete == 1,
           f"a 60 byte last packet at line 239: palette packets {stats.palette_packets}, "
           f"malformed {stats.malformed}, complete frames {stats.frames_complete}")
    expect(receiver.frames()[0].packed == pixels, "the picture with a 60 byte last packet differs")


def case_palette_line_last_packet():
    prop_last_packet_at_palette_line()
    with patched(sr, "is_palette_datagram", is_palette_ignoring_flag):
        must_fail("the flag bit ignored", prop_last_packet_at_palette_line)
    receiver = sr.VideoReceiver()
    receiver.feed(palette_datagram(1, [(i, i, i) for i in range(16)]), 0.0)
    expect(receiver.snapshot().palette_packets == 1, "a palette packet is no longer one")


def case_palette_packets():
    receiver = sr.VideoReceiver()
    one = [(i, 2 * i, 255 - i) for i in range(16)]
    two = [(255 - i, i, 3) for i in range(16)]
    for now, (generation, colours) in enumerate(((4, one), (4, one), (5, two), (5, two))):
        receiver.feed(palette_datagram(generation, colours), float(now))
    stats = receiver.snapshot()
    expect(stats.palette_packets == 4 and stats.palette_generations == [4, 5] and stats.malformed == 0,
           f"palette packets: {stats.palette_packets}, generations {stats.palette_generations}")
    expect(receiver.palettes[4][1] == tuple(one) and receiver.latest_palette.colours == tuple(two),
           "palette colours differ from what was sent")
    expect(stats.datagrams == 4 and stats.frames_complete == 0, "a palette packet counted as video")
    receiver.feed(struct.pack("<HHH", 6, 0, 238) + sr.PALETTE_FORMAT + bytes(48), 9.0)
    receiver.feed(struct.pack("<HHH", 6, 0, 239) + bytes([0x80, 0x01, 1, 4, 2, 0]) + bytes(48), 9.0)
    expect(receiver.snapshot().malformed == 2, "a 60 byte packet that is no palette and no picture was accepted")


# ------------------------------------------------------------------- audio --


def prop_gaps(make_stats):
    stats = make_stats()
    for number in (0, 1, 2, 5, 6, 10, 11):
        stats.note(number)
    expect(stats.missing == 5 and stats.gap_events == 2 and stats.largest_gap == 3,
           f"0 1 2 5 6 10 11: missing {stats.missing}, events {stats.gap_events}, "
           f"largest {stats.largest_gap}")
    wrap = make_stats()
    for number in (0xFFFD, 0xFFFE, 0xFFFF, 0, 1):
        wrap.note(number)
    expect(wrap.missing == 0 and wrap.gap_events == 0, "a wrap of the 16 bit number is a gap")
    wrap.note(3)
    expect(wrap.missing == 1, "a gap just after the wrap is not seen")
    late = make_stats()
    for number in (5, 6, 8, 7, 9):
        late.note(number)
    expect(late.reordered == 1 and late.missing == 1, f"late packet: {late}")
    repeat = make_stats()
    for number in (3, 3, 4):
        repeat.note(number)
    expect(repeat.reordered == 1 and repeat.missing == 0, f"repeated packet: {repeat}")


class EventCounter:
    """Defect: counts a run of missing packets as one."""

    def __init__(self):
        self.inner = sr.SequenceStats()

    def note(self, number):
        before = self.inner.missing
        self.inner.note(number)
        self.inner.missing = before + (1 if self.inner.missing > before else 0)

    def __getattr__(self, name):
        return getattr(self.inner, name)


def case_sequence_gaps():
    prop_gaps(sr.SequenceStats)
    must_fail("a run of missing packets counted once", lambda: prop_gaps(EventCounter))


def case_link_rate():
    sink = sr.AudioReceiver("wifi")
    for number in range(126):
        sink.feed(wifi_audio(number, [0] * 192), number * 0.008)
    expect(sr.rate_text(sink.snapshot()) == "125 packets/s, 0.39 Mbit/s", sr.rate_text(sink.snapshot()))
    expect(sr.link_rate(sr.VideoStats()) == (0.0, 0.0), "a stream without packets has a rate")


def case_gap_positions():
    stats = sr.SequenceStats()
    for number in (0, 1, 4, 5, 7):
        stats.note(number)
    expect(stats.gaps == [(2, 2), (6, 1)] and stats.last == 7, f"gaps {stats.gaps}, last {stats.last}")
    receiver = sr.VideoReceiver()
    packets = frame_datagrams(3, bytes(range(192)) * 240, 0, 8)
    for packet in packets[:-1]:
        receiver.feed(packet, 0.0)
    expect(receiver.ends_open() and not receiver.snapshot().sequence.missing, "a lost last packet is not seen")
    receiver.feed(packets[-1], 0.0)
    expect(not receiver.ends_open(), "a whole frame counts as open")
    receiver = sr.VideoReceiver()
    for packet in packets[:5] + packets[6:]:
        receiver.feed(packet, 0.0)
    expect(not receiver.ends_open() and receiver.snapshot().sequence.gaps == [(5, 1)],
           "a packet lost inside the last frame counts as a lost last packet")


def case_audio_measurement_edges():
    receiver = sr.AudioReceiver()
    started = receiver.begin_measurement()
    expect(receiver.snapshot(started + 2).max_interarrival_s == 2, "silent phase wait")
    receiver.feed(wifi_audio(0, [0] * 192), started + 0.5)
    receiver.feed(wifi_audio(1, [0] * 192), started + 0.6)
    stats = receiver.snapshot(started + 0.7)
    expect(abs(stats.max_interarrival_s - 0.5) < 1e-6, "initial silence")
    stats = receiver.snapshot(started + 1.6)
    expect(abs(stats.max_interarrival_s - 1) < 1e-6, "trailing silence")


def case_wifi_probe_errors():
    for code, reason, skip in (
        (501, "The FPGA has no WiFi stream block", True),
        (503, "WiFi link is down or has no IP address", True),
        (503, "The WiFi stream hardware has not released its buffer yet", False),
        (404, "Network Host Resolve Error", False),
        (404, "", True),
        (400, "Invalid parameter", False),
    ):
        text = json.dumps({"errors": [reason]}) if reason else "<h1>Not Found</h1>"
        with patched(ws, "call_stream", lambda *args, **kwargs: (code, text)):
            try:
                ws.start_wifi(None, "audio", "192.0.2.1", probe=True)
            except ws.Unsupported:
                expect(skip, f"HTTP {code} {reason}: unexpected skip")
            except Failure:
                expect(not skip, f"HTTP {code} {reason}: unexpected failure")
            else:
                raise Failure(f"HTTP {code} {reason}: unexpected success")


def case_audio_wifi():
    rng = random.Random(3)
    for half in (True, False):
        for mulaw in (False, True):
            receiver = sr.AudioReceiver("wifi", keep_samples=1000)
            samples = [rng.randrange(256) for _ in range(192)] if mulaw \
                else [rng.randrange(-30000, 30000) for _ in range(192)]
            now = 0.0
            for number in (0, 1, 2, 4, 5):  # packet 3 is lost
                receiver.feed(wifi_audio(number, samples, mulaw, half), now, "192.0.2.9")
                now += 0.008 if number != 2 else 0.016
            stats = receiver.snapshot()
            expect(stats.malformed == 0 and stats.sequence.missing == 1 and stats.sequence.gap_events == 1
                   and stats.sequence.first == 0, f"half {half} mulaw {mulaw}: {stats}")
            expect(receiver.rate_hz == (24000 if half else 48000) and receiver.mulaw == mulaw, "format")
            expected = sr.mulaw_decode(bytes(samples)) if mulaw else samples
            expect(list(receiver.samples[:192]) == expected, f"half {half} mulaw {mulaw}: samples differ")
            expect(abs(stats.max_interarrival_s - 0.016) < 1e-9 and stats.late_packets == 0,
                   f"inter-arrival {stats.max_interarrival_s}")
    late = sr.AudioReceiver("wifi", late_after_s=0.05)
    late.feed(wifi_audio(0, [0] * 192), 0.0)
    late.feed(wifi_audio(1, [0] * 192), 0.2)
    expect(late.snapshot().late_packets == 1 and late.pop_window_gap() == 0.2
           and late.pop_window_gap() == 0.0, "late arrival or window gap")


def case_audio_malformed_and_wired():
    receiver = sr.AudioReceiver("wifi")
    good = wifi_audio(0, [1] * 192)
    reserved = bytes([good[0], good[1], 0x02, 0]) + good[4:]
    nonzero = good[:3] + b"\x01" + good[4:]
    for packet in (good[:-2], reserved, nonzero, wifi_audio(1, [1] * 192, mulaw=True)[:-1] + b"", b"\x00"):
        receiver.feed(packet, 0.0)
    expect(receiver.snapshot().malformed == 5, f"malformed audio: {receiver.snapshot().errors}")
    wired = sr.AudioReceiver("wired", keep_samples=400)
    packet = struct.pack("<H", 9) + struct.pack("<384h", *range(384))
    wired.feed(packet, 0.0)
    wired.feed(packet[:-2], 0.1)
    stats = wired.snapshot()
    expect(len(packet) == 770 and stats.malformed == 1 and stats.samples == 384
           and list(wired.samples[:5]) == [0, 1, 2, 3, 4], f"wired audio: {stats}")


# ------------------------------------------------------------------ socket --


def case_udp_receiver():
    video = sr.VideoReceiver()
    audio = sr.AudioReceiver("wifi")
    pixels = picture(sr.NTSC_LINES, 8)
    with sr.UdpReceiver(video, name="video") as vrx, sr.UdpReceiver(audio, name="audio") as arx:
        with sr.UdpReceiver(sr.AudioReceiver("wifi"), accept=["203.0.113.5"], name="filtered") as frx:
            sender = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                for packet in frame_datagrams(0, pixels, 0, 255):
                    sender.sendto(packet, ("127.0.0.1", vrx.port))
                for number in range(10):
                    sender.sendto(wifi_audio(number, [5] * 192), ("127.0.0.1", arx.port))
                sender.sendto(wifi_audio(0, [5] * 192), ("127.0.0.1", frx.port))
            finally:
                sender.close()
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and not (
                    video.snapshot().frames_complete and audio.snapshot().datagrams == 10
                    and frx.foreign):
                time.sleep(0.01)
            expect(video.snapshot().frames_complete == 1 and video.frames()[0].packed == pixels,
                   "the frame did not arrive over the socket")
            expect(audio.snapshot().datagrams == 10
                   and sr.sender_addresses(audio.snapshot().senders) == {"127.0.0.1"},
                   "audio did not arrive over the socket")
            expect(frx.foreign == 1 and frx.sink.snapshot().datagrams == 0,
                   "a sender outside the accepted set was counted")


# -------------------------------------------------------------- screenshots --


def png_chunk(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))


def build_png(indices, height, palette, depth=4, line_filter=0):
    """A reference PNG writer: high nibble is the left pixel, one filter byte before each line."""
    rows = b"".join(bytes([line_filter]) + bytes((indices[i] << 4) | indices[i + 1]
                                                 for i in range(row * 384, (row + 1) * 384, 2))
                    for row in range(height))
    return (shot.PNG_SIGNATURE + png_chunk(b"IHDR", struct.pack(">IIBBBBB", 384, height, depth, 3, 0, 0, 0))
            + png_chunk(b"PLTE", b"".join(bytes(colour) for colour in palette))
            + png_chunk(b"IDAT", zlib.compress(rows)) + png_chunk(b"IEND", b""))


def prop_png(parse):
    rng = random.Random(4)
    palette = tuple((rng.randrange(256), rng.randrange(256), rng.randrange(256)) for _ in range(16))
    for height in sr.HEIGHTS:
        indices = bytes(rng.randrange(16) for _ in range(384 * height))
        bitmap = parse(build_png(indices, height, palette))
        expect(bitmap.height == height and bitmap.palette == palette, f"{height} lines: size or palette")
        expect(bitmap.indices == indices, f"{height} lines: pixels differ")


def parse_without_nibble_swap(data):
    """Defect: PNG pixels read with the left pixel in the low nibble, as raw is."""
    bitmap = shot.parse_png(data)
    flipped = bytearray(bitmap.indices)
    flipped[0::2], flipped[1::2] = bitmap.indices[1::2], bitmap.indices[0::2]
    return shot.Bitmap(bitmap.width, bitmap.height, bitmap.palette, bytes(flipped))


def case_screenshot_formats():
    prop_png(shot.parse_png)
    must_fail("nibble order of raw used for PNG", lambda: prop_png(parse_without_nibble_swap))
    must_fail("rows read upside down", lambda: prop_png(lambda data: _upside_down(shot.parse_png(data))))
    raw = bytes([0x21, 0x43] * 96) * 240
    height, indices = shot.parse_raw(raw)
    expect(height == 240 and indices[:4] == bytes([1, 2, 3, 4]), "raw: the left pixel is the low nibble")
    for bad in (raw[:-1], bytes(192 * 241), b""):
        try:
            shot.parse_raw(bad)
        except Failure:
            continue
        raise Failure(f"raw screenshot of {len(bad)} bytes accepted")
    black, colours = bytes(384 * 240), [(0, 0, 0)] * 16
    good = build_png(black, 240, colours)
    for label, bad in (("signature", b"X" + good[1:]), ("size", good[:-1]), ("tail", good + b"\0"),
                       ("CRC", good[:20] + bytes([good[20] ^ 1]) + good[21:]),
                       ("depth", build_png(black, 240, colours, depth=8)),
                       ("palette", build_png(black, 240, colours[:15])),
                       ("line filter", build_png(black, 240, colours, line_filter=1))):
        try:
            shot.parse_png(bad)
        except Failure:
            continue
        raise Failure(f"PNG with a bad {label} accepted")
    expect(shot.single_colour(bytes([3] * 10)) == 3 and shot.single_colour(bytes([3] * 9 + [4])) is None,
           "single_colour")


def _upside_down(bitmap):
    rows = [bitmap.indices[i:i + 384] for i in range(0, len(bitmap.indices), 384)]
    return shot.Bitmap(bitmap.width, bitmap.height, bitmap.palette, b"".join(reversed(rows)))


# ------------------------------------------------------- pictures and tones --


def bars_picture(height, swap=None):
    """The colour bars of wifi_fixture.asm as 384 pixel lines of colour indices."""
    top = (height - 200) // 2
    rows = []
    for y in range(height):
        row = bytearray(384)
        if top <= y < top + 200:
            for column in range(40):
                colour = column & 15
                if swap and column in swap:
                    colour = swap[column]
                row[32 + 8 * column:40 + 8 * column] = bytes([colour]) * 8
        rows.append(bytes(row))
    return b"".join(rows)


def case_bars_picture():
    for height in sr.HEIGHTS:
        expect(ws.bars_errors(bars_picture(height), height) == [], f"{height} lines: the bars picture is refused")
        must = ws.bars_errors(bars_picture(height, swap={7: 3}), height)
        expect(must, f"{height} lines: one wrong column was not found")
        expect(ws.bars_errors(bytes(384 * height), height), f"{height} lines: a black picture passes")
        expect(ws.bars_errors(bars_picture(height)[:-1], height), "a short picture passes")
    must_fail("a column in the wrong colour",
              lambda: expect(not ws.bars_errors(bars_picture(240, swap={39: 0}), 240), "found"))


def case_flip_picture():
    expect(ws.flip_colour(bytes([2]) * 1000) == 2 and ws.flip_colour(bytes([5]) * 1000) == 5, "flip colours")
    for label, picture in (("two colours", bytes([2] * 500 + [5] * 500)), ("another colour", bytes([7] * 100)),
                           ("black", bytes(100))):
        must_fail(label, lambda picture=picture: ws.flip_colour(picture))


def ladder_samples(rate, standard, lead_seconds=2.4, note_swap=None, cutoff=None, level=8000, click=0, tail_seconds=1.0,
                   click_decay=0.014):
    ratio = ws.CLOCK_HZ[standard] / ws.CLOCK_HZ["PAL"]
    slot = round(rate * ws.LADDER_FRAMES_PER_NOTE / ws.VIC_HZ[standard])
    out = [0] * round(rate * lead_seconds)
    for index, base in enumerate(ws.LADDER_FREQUENCIES):
        frequency = base * ratio
        if note_swap and index == note_swap[0]:
            frequency = note_swap[1] * ratio
        out += [int(level * math.sin(2 * math.pi * frequency * n / rate)) for n in range(slot)]
    out += [0] * round(rate * tail_seconds)
    for start in (round(rate * lead_seconds), len(out) - round(rate * tail_seconds)):  # the SID volume goes on and off
        for n in range(min(round(rate * click_decay * 7), len(out) - start)):
            out[start + n] += int(click * math.exp(-n / (rate * click_decay)))
    return out[:cutoff] if cutoff else out


def case_ladder():
    for standard in ("PAL", "NTSC"):
        for half in (True, False):
            rate = ws.audio_rate(standard, half)
            ws.check_ladder(ladder_samples(rate, standard), rate, standard)
            ws.check_ladder(ladder_samples(rate, standard, level=300, click=19000), rate, standard)
            # The last note is the first one again, and a long capture has room for a ladder after it
            ws.check_ladder(ladder_samples(rate, standard, level=300, click=19000, tail_seconds=4.0), rate, standard)
            # A slow click covers the whole first note, so the last note is the purer one of the two
            ws.check_ladder(ladder_samples(rate, standard, click=25000, click_decay=0.1, tail_seconds=4.0), rate, standard)
    rate = ws.audio_rate("NTSC", True)
    pal_pitch = ladder_samples(rate, "PAL")
    must_fail("PAL pitch heard in NTSC", lambda: ws.check_ladder(pal_pitch, rate, "NTSC"))
    wrong_note = ladder_samples(ws.audio_rate("PAL", True), "PAL", note_swap=(5, 164.8))
    must_fail("one wrong note", lambda: ws.check_ladder(wrong_note, ws.audio_rate("PAL", True), "PAL"))
    for index, label in ((0, "first"), (7, "highest"), (14, "last")):
        wrong = ladder_samples(ws.audio_rate("PAL", True), "PAL", note_swap=(index, 196.0))
        must_fail(f"a wrong {label} note", lambda wrong=wrong: ws.check_ladder(wrong, ws.audio_rate("PAL", True), "PAL"))
    short = ladder_samples(ws.audio_rate("PAL", True), "PAL", cutoff=60000)
    must_fail("a ladder cut short", lambda: ws.check_ladder(short, ws.audio_rate("PAL", True), "PAL"))


def case_tap_sees_every_datagram():
    receiver = sr.VideoReceiver()
    seen = []
    receiver.tap = lambda data, now: seen.append(len(data))
    receiver.feed(b"junk", 0.0)
    for packet in frame_datagrams(1, picture(240, 2), 0, 17):
        receiver.feed(packet, 0.0)
    expect(len(seen) == 16 and seen[0] == 4 and receiver.snapshot().malformed == 1,
           f"the tap saw {len(seen)} datagrams")


def case_address_probe_is_not_a_packet():
    sink = sr.AudioReceiver("wifi")
    with sr.UdpReceiver(sink, name="probe") as udp, \
            socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
        # The end marker is malformed on purpose: once it is counted, the two before it were read.
        for data in (bytes(2), b"\x00\x01", b"end"):
            sender.sendto(data, ("127.0.0.1", udp.port))
        deadline = time.monotonic() + 5.0
        while sink.snapshot().packet_sizes[3] == 0 and time.monotonic() < deadline:
            time.sleep(0.01)
    stats = sink.snapshot()
    expect(dict(stats.packet_sizes) == {2: 1, 3: 1} and stats.malformed == 2,
           f"sizes {dict(stats.packet_sizes)}, malformed {stats.malformed}")
    expect(udp.address_probes == 1, f"{udp.address_probes} address probes counted")


def case_radio_stalls() -> None:
    def losses(*events: tuple[str, float]) -> tuple[int, int]:
        """Missing and unexplained packets of a stream of one packet every 8 ms with these events.

        ("pause", s) holds the next packet back, ("lose", n) skips n numbers and ("run", s) sends for s seconds.
        """
        audio, now, number = sr.AudioReceiver("wifi"), 0.0, 0
        for kind, value in (("run", 2.0), *events, ("run", 2.0)):
            if kind == "pause":
                now += value
            elif kind == "lose":
                number += int(value)
            else:
                for _ in range(round(value / 0.008)):
                    audio.feed(struct.pack("<HBB", number, 4, 0) + bytes(384), now)
                    now, number = now + 0.008, number + 1
        stats = audio.snapshot()
        return stats.sequence.missing, stats.unexplained_missing

    expect(losses() == (0, 0), "a stream without loss")
    expect(losses(("pause", 0.295), ("lose", 29)) == (29, 0), "a loss with the end of a stall is explained")
    expect(losses(("pause", 0.295), ("run", 0.5), ("lose", 29)) == (29, 0),
           "a loss after the packets that the module held is explained")
    expect(losses(("pause", 0.295), ("run", 1.5), ("lose", 1)) == (1, 1), "a loss 1.5 s after a stall is not")
    expect(losses(("lose", 1), ("run", 0.5), ("pause", 0.295)) == (1, 1), "a loss before a stall is not")
    expect(losses(("pause", 0.08), ("lose", 1)) == (1, 1), "a loss with a short pause is not")

    def fault(*windows: tuple[float, int, int, float], count: int = 60) -> str | None:
        """The verdict on `count` windows; each (pause in s, missing, unexplained, fps) replaces one of 50 fps."""
        timeline = wl.Timeline(None, None)
        for wait, missing, unexplained, fps in [*windows, *[(0.05, 0, 0, 50.0)] * (count - len(windows))]:
            timeline.windows.append(wl.Window(0.0, 10.0, fps, missing, unexplained, 1250,
                                              wait if wait > wl.RADIO_STALL_S else 0.0, wait))
        worst = timeline.worst()
        if worst["min_running_fps"] < 49.0:
            return "frame rate"
        return wl.stall_fault(worst)

    expect(fault() is None, "a run without loss and stalls passes")
    expect(fault((0.295, 29, 0, 48.0)) is None, "a loss in a stall passes")
    expect(fault(*[(0.05, 1, 1, 50.0)] * 3) is None, "3 unexplained losses in 10 minutes pass")
    expect("4 of 4" in (fault(*[(0.05, 1, 1, 50.0)] * 4) or ""), "4 unexplained losses in 10 minutes fail")
    expect("2 of 2" in (fault(*[(0.05, 1, 1, 50.0)] * 2, count=6) or ""), "2 unexplained losses in one minute fail")
    expect("4 of 33" in (fault((0.295, 33, 4, 48.0)) or ""), "unexplained losses in a window with a stall count")
    expect(fault((0.05, 0, 0, 48.0)) == "frame rate", "a low frame rate without a stall fails")
    expect(fault((0.295, 0, 0, 45.0)) == "frame rate", "a lower frame rate than the stall explains fails")
    expect("no packet for" in (fault((1.2, 150, 0, 44.0)) or ""), "a stall of more than a second fails")
    expect(fault(*[(0.2, 5, 0, 49.5)] * 6) is None, "stalls in 10% of the windows pass")
    expect("7 of 60" in (fault(*[(0.2, 5, 0, 49.5)] * 7) or ""), "stalls in more than 10% of the windows fail")


CASES = (
    ("PackBits round trip, with 128 byte literal and run edges", case_packbits_round_trip),
    ("PackBits rejects damaged data and takes the count bytes at their edges", case_packbits_rejects_damage),
    ("a frame with no runs grows by 0.8% and decodes", case_no_run_frame_growth),
    ("mu-law decode table points", case_mulaw),
    ("video frames assemble in PAL and NTSC, coded and uncoded", case_video_frames_and_lines),
    ("a lost video packet loses only its own lines", case_video_lost_packet),
    ("a lost last packet leaves the frame incomplete", case_video_lost_last_packet),
    ("frame rate from arrival times and frame numbers", case_video_rates),
    ("malformed video packets are counted, not raised", case_video_malformed_is_counted),
    ("an end packet closes a frame that ended early and is not malformed", case_video_end_packet),
    ("late packets cannot reopen a frame that ended early", case_late_ended_frame),
    ("a late packet cannot reopen a frame that was retired as partial", case_late_retired_frame),
    ("palette packets and their generations", case_palette_packets),
    ("a 60 byte last packet that starts at line 239 is video, not a palette", case_palette_line_last_packet),
    ("packet number gaps are counted as packets and as events", case_sequence_gaps),
    ("packets a second and Mbit/s of a stream", case_link_rate),
    ("the place of every gap and a lost last video packet are known", case_gap_positions),
    ("audio measurement includes initial and trailing silence", case_audio_measurement_edges),
    ("Wi-Fi probe skips only unsupported features or link down", case_wifi_probe_errors),
    ("Wi-Fi audio formats, gaps and inter-arrival times", case_audio_wifi),
    ("malformed Wi-Fi audio and wired audio", case_audio_malformed_and_wired),
    ("the socket thread feeds the receivers", case_udp_receiver),
    ("the address probe of a stream start is not counted as a packet", case_address_probe_is_not_a_packet),
    ("screenshot PNG and raw decode", case_screenshot_formats),
    ("the colour bars check finds a wrong column and a black picture", case_bars_picture),
    ("the flip check finds a picture of two colours", case_flip_picture),
    ("the tone ladder check in PAL and NTSC at both rates", case_ladder),
    ("a tap sees every datagram, malformed ones included", case_tap_sees_every_datagram),
    ("packets may be lost only in a radio stall, and stalls have limits", case_radio_stalls),
)


def main() -> int:
    cli.device_free_arguments(__doc__)
    try:
        for label, case in CASES:
            with check(label):
                case()
    except Failure as exc:
        suite_fail(NAME, str(exc))
        return 1
    suite_ok(NAME)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
