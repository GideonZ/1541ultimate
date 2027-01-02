#!/usr/bin/env python3
# Gate check: the stream receiver decodes and counts the Wi-Fi and wired streams.

"""Host tests of tests/lib/stream_receiver.py and screenshot_decode.py, no device.

The Wi-Fi hardware suites trust these two modules for every number they report,
so each property is checked twice: against the module, and against a copy of the
module with one defect built in, which has to fail the same check. A property
that both versions pass measures nothing.
"""

import contextlib
import hashlib
import json
import math
import random
import socket
import struct
import subprocess
import sys
import time
import zlib
from types import SimpleNamespace
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import screenshot_decode as shot  # noqa: E402
import stream_encoder as se  # noqa: E402
import wifi_stream as ws  # noqa: E402
import stream_receiver as sr  # noqa: E402
import wifi_load as wl  # noqa: E402
from report import Failure, check, check_skip, check_start, detail, suite_fail, suite_ok  # noqa: E402

NAME = "stream_receiver_test"


# ----------------------------------------------------------- reference side --


VECTORS = Path(__file__).with_name("stream_vectors.txt")


def vectors(kind: str) -> dict:
    """The vectors of one kind by name: the fields of the heading and, for a picture, its code, or for
    sound, its packets."""
    found: dict[str, tuple[list[str], list[bytes]]] = {}
    current = None
    for line in VECTORS.read_text().splitlines():
        words = line.split()
        if not words or words[0] == "#":
            continue
        if words[0] in ("picture", "sound"):
            current = found.setdefault(words[1], (words[2:], [])) if words[0] == kind else None
        elif current is not None:
            current[1].append(bytes.fromhex(line))
    return {name: (fields, lines if kind == "sound" else b"".join(lines))
            for name, (fields, lines) in found.items()}


def wired_datagrams(frame, pixels, first_number):
    """An uncoded picture as the wired stream sends it: packed pixels, four lines a packet."""
    height = len(pixels) // sr.BYTES_PER_LINE
    packets = []
    for line in range(0, height, 4):
        field = line | (0x8000 if line + 4 == height else 0)
        packets.append(struct.pack("<HHHHBBH", (first_number + len(packets)) & 0xFFFF, frame, field, 384, 4, 4, 0)
                       + pixels[line * sr.BYTES_PER_LINE:(line + 4) * sr.BYTES_PER_LINE])
    return packets


def picture(height, seed=1):
    """A frame of runs of different lengths."""
    rng = random.Random(seed)
    out = bytearray()
    while len(out) < height * sr.BYTES_PER_LINE:
        out += bytes([rng.randrange(256)]) * rng.choice((1, 1, 2, 5, 40, 192, 300))
    return bytes(out[:height * sr.BYTES_PER_LINE])


# Code that no test decodes: the receiver keeps it as it arrives.
ANY_CODE = bytes(range(200))


def palette_datagram(generation, colours):
    rgb = b"".join(bytes(colour) for colour in colours)
    return struct.pack("<HHH", generation, 0, 239) + sr.PALETTE_FORMAT + rgb


def silent_block(number, half=True):
    """The one packet of a block of silence."""
    packet, = se.encode_sound([(0, 0)] * se.SOUND_PAIRS, half=half)
    return struct.pack("<H", number) + packet[2:]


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


# ------------------------------------------------------------ test vectors --


def pairs_digest(pairs) -> str:
    return hashlib.sha256(b"".join(struct.pack("<hh", left, right) for left, right in pairs)).hexdigest()


def prop_picture_vectors():
    for name, (fields, code) in vectors("picture").items():
        expect(len(code) == int(fields[0]), f"{name}: the vector holds {len(code)} bytes, not {fields[0]}")
        pixels, right = sr.decode_picture(code)
        expect(hashlib.sha256(pixels).hexdigest() == fields[1] and right == sr.PAL_LINES,
               f"{name}: the decoded picture differs, {right} lines right")
        expect(pixels == se.PICTURES[name](), f"{name}: the pixels differ from the source")
        expect(se.encode_picture(pixels) == code, f"{name}: the encoder of the tests gives other code")


def prop_sound_vectors():
    for name, (fields, packets) in vectors("sound").items():
        source, mode, half = se.SOUNDS[name]
        expect(fields[0] == mode and int(fields[1]) == (24000 if half else 48000), f"{name}: heading {fields}")
        pairs = []
        for packet in packets:
            pairs += sr.decode_sound(packet)[1]
        expect(pairs_digest(pairs) == fields[2], f"{name}: the decoded pairs differ")
        expect(se.encode_sound(source(), mode, half=half) == packets,
               f"{name}: the encoder of the tests gives other packets")


def case_picture_vectors():
    expect(set(vectors("picture")) == set(se.PICTURES) and len(se.PICTURES) == 3, "three pictures")
    prop_picture_vectors()
    wrong = list(sr.START_PERCENT)
    wrong[1] = wrong[1] + 8    # above and left are colour 0, the first bit of the pixel
    with patched(sr, "START_PERCENT", wrong):
        must_fail("one start percentage wrong", prop_picture_vectors)


def case_sound_vectors():
    expect({"stereo", "mono", "divided"} <= set(vectors("sound")), "a stereo, a mono and a divided block")
    divided = vectors("sound")["divided"][1]
    expect(len(divided) == 2 and divided[0][:2] == divided[1][:2] and divided[0][3] == 0 and divided[1][3] > 0,
           "the divided block is not two packets with one number")
    expect([len(packet) for packet in vectors("sound")["exact"][1]] == [1424, 240],
           "a packet of exactly 1,424 bytes does not end there")
    padded, = vectors("sound")["reserved"][1]
    expect(len(padded) == 771 and padded[-1] == 0, "a packet that would have 770 bytes has not one more of 0")
    for wrong in (padded[:-1], padded[:-1] + b"\1"):
        try:
            sr.decode_sound(wrong)
        except sr.StreamFormatError:
            continue
        raise Failure(f"a packet of {len(wrong)} bytes with the end {wrong[-1]} was decoded")
    prop_sound_vectors()
    with patched(sr, "SOUND_FULL", sr.SOUND_FULL + 1):
        must_fail("a packet that ends one byte later", prop_sound_vectors)


DOCUMENT = Path(__file__).resolve().parents[2] / "doc" / "stream_formats.md"


def fenced(text: str, language: str) -> list[str]:
    return [block.split("\n```")[0] for block in text.split(f"```{language}\n")[1:]]


def prop_document(text: str):
    """The examples of the document and its two decoders, against the receiver library and the vectors."""
    blocks = [bytes.fromhex(block) for block in fenced(text, "hex")]
    expect(len(blocks) == 2, f"{len(blocks)} examples")
    video, sound = blocks
    receiver = sr.VideoReceiver()
    receiver.feed(video, 0.0)
    expect(receiver.snapshot().frames_complete == 1, f"the picture example: {receiver.snapshot().errors}")
    frame = receiver.frames()[0]
    expect((frame.number, frame.height, frame.indices) == (1234, 272, se.picture_dot()), "the picture example")
    expect(frame.code == vectors("picture")["dot"][1], "the picture example is not that of the vectors")
    expect(sr.decode_sound(sound) == (0, se.sound_ramp(), True), "the sound example")
    expect([sound] == vectors("sound")["ramp"][1], "the sound example is not that of the vectors")
    written: dict = {}
    for block in fenced(text, "python"):
        exec(block, written)  # noqa: S307 - the code of this repository's own document
    for name, (_, code) in vectors("picture").items():
        expect(written["decode_picture"](code) == se.PICTURES[name](), f"the document's decoder: picture {name}")
    for name, (_, packets) in vectors("sound").items():
        for packet in packets:
            try:
                read = written["decode_sound"](packet)
            except ValueError as exc:
                raise Failure(f"the document's decoder refuses a {name} packet: {exc}") from None
            expect(read == sr.decode_sound(packet), f"the document's decoder: {name}")
            for wrong in (packet[:-1], packet + b"\0", packet[:3] + b"\xc0" + packet[4:], packet[:2] + b"\x10" + packet[3:]):
                try:
                    written["decode_sound"](wrong)
                except ValueError:
                    continue
                raise Failure(f"the document's decoder accepts a damaged {name} packet")


def case_document():
    text = DOCUMENT.read_text()
    prop_document(text)
    for label, old, new in (("a division after 1,425 bytes", ">= 1424:", ">= 1425:"),
                            ("a packet of 770 bytes", "771 if packet[-1] == 0 else 0", "770"),
                            ("another start value", "start = 300 if", "start = 299 if"),
                            ("another frame number in the picture example", "```hex\n00 00 d2 04", "```hex\n00 00 d3 04")):
        expect(old in text, f"{old!r} is not in the document")
        must_fail(label, lambda old=old, new=new: prop_document(text.replace(old, new, 1)))


# ------------------------------------------------------------------- video --


def case_video_frames_and_lines():
    dot = se.picture_dot()
    code = vectors("picture")["dot"][1]
    for height in sr.HEIGHTS:
        receiver = sr.VideoReceiver()

        def refuse(*_args):
            raise AssertionError("a picture was decoded while packets arrived")

        with patched(sr, "decode_picture", refuse):
            for packet in se.picture_packets(code, 3, 0, height):
                receiver.feed(packet, 0.0, "192.0.2.1")
        stats = receiver.snapshot()
        expect(stats.frames_complete == 1 and stats.malformed == 0 and stats.heights == {height: 1},
               f"{height} lines: {stats}")
        frame = receiver.frames()[0]
        expect(frame.indices == dot[:height * 384], f"{height} lines: the picture differs")
        expect(frame.packed == sr.pack_indices(dot[:height * 384]), "packed pixels differ from the colours")
        expect(bytes(receiver.canvas[:height * 192]) == frame.packed, "the canvas does not show the frame")
        pixels = picture(height, height)
        wired = sr.VideoReceiver()
        packets = wired_datagrams(1, pixels, 0)
        for packet in packets:
            wired.feed(packet, 0.0)
        expect(wired.frames()[0].packed == pixels and wired.snapshot().heights == {height: 1},
               f"{height} lines: the wired picture differs")
    expect(len(packets[0]) == 780 and len(wired_datagrams(1, picture(272), 0)) == 68,
           "a wired PAL frame is 68 packets of 780 bytes")


def case_pictures_decode_after_the_recording():
    receiver = sr.VideoReceiver(keep_frames=8)
    number = 0
    for frame, name in enumerate(("dot", "bars", "dot", "letters")):
        for packet in se.picture_packets(vectors("picture")[name][1], frame, number):
            receiver.feed(packet, 0.0)
            number += 1
    frames = receiver.frames()
    sr.decode_frames(frames, processes=2)
    with patched(sr, "decode_picture", None):
        expect([f.indices for f in frames] == [se.PICTURES[n]() for n in ("dot", "bars", "dot", "letters")],
               "the pictures of the processes differ")


NOISE_SEED = 5


def noise_picture():
    rng = random.Random(NOISE_SEED)
    return bytes(rng.randrange(16) for _ in range(384 * 272))


def case_video_lost_packets():
    source = noise_picture()
    code = se.encode_picture(source)
    packets = se.picture_packets(code, 2, 100)
    expect(len(code) > 0x7FFF and len(packets) > 30, f"random pixels: {len(code)} bytes, too few to test with")
    dot = vectors("picture")["dot"][1]
    for label, lost in (("the first", 0), ("a middle", 11), ("the last", len(packets) - 1)):
        receiver = sr.VideoReceiver()
        first = se.picture_packets(dot, 1, 99)
        for packet in first:
            receiver.feed(packet, 0.0)
        for index, packet in enumerate(packets):
            if index != lost:
                receiver.feed(packet, 0.0)
        stats = receiver.snapshot()
        expect(stats.frames_complete == 1 and stats.malformed == 0, f"{label} packet lost: {stats}")
        expect(receiver.ends_open() == (label == "the last"), f"{label} packet lost: open end")
        # The lines decoded from the bytes before the gap are right, and the canvas keeps the rest.
        partial = receiver.partial_frame()
        right = partial.right_lines()
        expected_right = {0: 0, 11: 272 * 11 * 1440 // len(code) - 2}.get(lost, 250)
        expect(right >= max(0, expected_right) and (lost or right == 0), f"{label}: {right} lines right")
        canvas = sr.unpack_indices(bytes(receiver.canvas))
        expect(canvas[:right * 384] == source[:right * 384], f"{label}: a line before the gap is wrong")
        expect(canvas[right * 384:] == se.picture_dot()[right * 384:], f"{label}: a line after the gap changed")
        for packet in se.picture_packets(dot, 3, 100 + len(packets)):
            receiver.feed(packet, 0.0)
        stats = receiver.snapshot()
        expect(stats.frames_complete == 2 and stats.frames_partial == 1, f"{label}: {stats.frames_partial} partial")
        expect(stats.sequence.missing == 1, f"{label}: {stats.sequence}")
        detail(f"{label} of {len(packets)} packets lost: {right} lines right")
    mutant = property(lambda self: self.height is not None)
    with patched(sr.Frame, "complete", mutant):
        receiver = sr.VideoReceiver()
        for packet in packets[:11] + packets[12:]:
            receiver.feed(packet, 0.0)
        must_fail("a frame counted whole with a packet missing",
                  lambda: expect(receiver.snapshot().frames_complete == 0, "the frame completed"))


def case_video_early_end():
    receiver = sr.VideoReceiver()
    for frame, height in ((1, 272), (2, 200), (3, 0), (4, 240)):
        for packet in se.picture_packets(ANY_CODE, frame, frame, height):
            receiver.feed(packet, 0.0)
    stats = receiver.snapshot()
    expect(stats.frames_ended_early == 2 and stats.frames_complete == 2 and stats.malformed == 0
           and stats.frames_partial == 0 and dict(stats.heights) == {272: 1, 240: 1}, f"{stats}")


def case_video_ended_before_its_second_line():
    bars = vectors("picture")["bars"][1]
    for height in (0, 1):
        receiver = sr.VideoReceiver()
        for packet in se.picture_packets(bars, 1, 0, 272):
            receiver.feed(packet, 0.0)
        before = bytes(receiver.canvas)
        for packet in se.picture_packets(se.encode_picture(b""), 2, 1, height):
            receiver.feed(packet, 0.0)
        stats = receiver.snapshot()
        expect(stats.frames_ended_early == 1 and bytes(receiver.canvas) == before,
               f"a picture of {height} lines: {stats.frames_ended_early} ended early, the canvas changed")


def case_zero_lines_repeat_the_frame_number():
    zero, = se.picture_packets(ANY_CODE, 3, 12, 0)
    complete, = se.picture_packets(ANY_CODE, 3, 11)
    _, last = se.picture_packets(bytes(1441), 3, 10)
    for prior, partial in ((complete, 0), (last, 1)):
        receiver = sr.VideoReceiver()
        for data in (prior, zero, zero, se.picture_packets(ANY_CODE, 4, 13)[0]):
            receiver.feed(data, 0)
        stats = receiver.snapshot()
        expect((stats.frames_ended_early, stats.frames_partial, stats.malformed) == (1, partial, 0),
               f"{stats.frames_ended_early} ended early, {stats.frames_partial} partial, {stats.malformed} malformed")


def case_zero_lines_before_frame_wrap():
    receiver = sr.VideoReceiver()
    for number, height in ((10, 272), (11, 0)):
        receiver.feed(se.picture_packets(ANY_CODE, 3, number, height)[0], 0)
    for offset in range(1, 65537):
        receiver.feed(se.picture_packets(ANY_CODE, 3 + offset, 11 + offset)[0], offset * 0.02)
    stats = receiver.snapshot()
    expect(stats.frames_complete == 65537 and receiver.frames()[-1].number == 3,
           f"frame 3 after wrap: {stats.frames_complete} complete, last frame {receiver.frames()[-1].number}")


def case_video_canvas_after_a_lost_packet():
    """Pictures that the canvas has not shown yet are drawn oldest first, so that a lost packet leaves the
    lines of the picture before, and a newer picture stays on top of the one with the loss."""
    source = noise_picture()
    broken = se.picture_packets(se.encode_picture(source), 2, 100)
    del broken[25]
    bars, dot = se.picture_bars(), se.picture_dot()
    receiver = sr.VideoReceiver()

    def show(*packets):
        for packet in packets:
            receiver.feed(packet, 0.0)

    def shown():
        return sr.unpack_indices(bytes(receiver.canvas))

    show(*se.picture_packets(vectors("picture")["bars"][1], 1, 0))
    show(*broken)
    right = receiver.partial_frame().right_lines()
    expect(100 < right < 272, f"{right} lines right, too few or too many to test with")
    show(*se.picture_packets(vectors("picture")["dot"][1], 3, 200, 100))
    expect(shown() == dot[:100 * 384] + source[100 * 384:right * 384] + bars[right * 384:],
           "a picture that ended early is not on top of the one with a lost packet")
    for packet in broken:
        show(packet[:2] + struct.pack("<H", 4) + packet[4:])
    show(*se.picture_packets(vectors("picture")["bars"][1], 5, 300))
    expect(shown() == bars, "a picture with a lost packet covers a newer one")


def case_video_canvas_after_several_early_ends():
    receiver = sr.VideoReceiver()
    pictures = vectors("picture")
    for frame, (code, height) in enumerate([(pictures["bars"][1], 272)] + [(pictures["dot"][1], 100)] * 50):
        for data in se.picture_packets(code, frame, frame * 10, height):
            receiver.feed(data, 0)
    expect(bytes(receiver.canvas)[100 * 192:] == sr.pack_indices(se.picture_bars()[100 * 384:]),
           "short pictures erased the lower lines")


def case_video_canvas_defers_decode():
    source = noise_picture()
    code = se.encode_picture(source)
    bars = vectors("picture")["bars"][1]
    for height in sr.HEIGHTS:
        receiver = sr.VideoReceiver()
        decode_picture = sr.decode_picture
        calls = []

        def decode(code, lines):
            calls.append(lines)
            return decode_picture(code, lines)

        with patched(sr, "decode_picture", decode):
            first = se.picture_packets(bars, 0, 0, height)
            feed_all(receiver, first, spacing=0)
            number = len(first)
            for frame in range(1, 51):
                packets = se.picture_packets(code, frame, number, height)
                feed_all(receiver, packets[:-1], spacing=0)
                number += len(packets)
            expect(not calls, f"{height} lines: feed decoded {len(calls)} pictures")
            _, right = decode_picture(code[:(len(packets) - 1) * sr.PICTURE_PAYLOAD], height)
            end = height * sr.PIXELS_PER_LINE
            prefix = right * sr.PIXELS_PER_LINE
            expected = source[:prefix] + se.picture_bars()[prefix:end] + bytes(len(source) - end)
            expect(sr.unpack_indices(receiver.canvas) == expected, f"{height} lines: canvas differs")
            expect(len(calls) <= sr.FRAMES_IN_FLIGHT + 1, f"{height} lines: canvas decoded {len(calls)} pictures")
            calls.clear()
            feed_all(receiver, se.picture_packets(bars, 51, number, height), spacing=0)
            expect(sr.unpack_indices(receiver.canvas)[:end] == se.picture_bars()[:end] and calls == [height],
                   f"{height} lines: new full picture did not cover the partial picture, decoded {calls}")


def case_video_packet_past_the_end():
    source = noise_picture()
    packets = se.picture_packets(se.encode_picture(source), 5)
    stray = packets[1][:4] + struct.pack("<H", len(packets) + 2) + packets[1][6:]
    for label, sent, complete in (("with a packet missing", packets[:2] + packets[3:], 0), ("whole", packets, 1)):
        receiver = sr.VideoReceiver()
        for packet in [stray, *sent]:
            receiver.feed(packet, 0.0)
        stats = receiver.snapshot()
        expect((stats.frames_complete, stats.malformed) == (complete, 1),
               f"a picture {label} after a packet past its end: {stats.frames_complete} complete, "
               f"{stats.malformed} malformed")
        if complete:
            expect(receiver.frames()[0].indices == source, "the picture differs")
    # The same packet after the last one, while the picture is still open.
    receiver = sr.VideoReceiver()
    for packet in [*packets[:2], *packets[3:], stray]:
        receiver.feed(packet, 0.0)
    stats = receiver.snapshot()
    expect(stats.malformed == 1 and receiver.partial_frame().code == b"".join(p[12:] for p in packets[:2]),
           f"a packet after the last one: {stats.malformed} malformed")
    receiver.feed(packets[2], 0.0)
    expect(receiver.frames()[0].code == b"".join(p[12:] for p in packets), "the code holds a packet after the last one")


def case_two_last_packets():
    first, middle, last = se.picture_packets(bytes(3000), 3, 0)
    other = struct.pack("<HHHHBBH", 3, 3, 0x8001, 384, 120, 4, 2) + middle[12:]
    receiver = sr.VideoReceiver()
    for packet in (last, last, other, first, middle):
        receiver.feed(packet, 0)
    stats = receiver.snapshot()
    expect(stats.malformed == 1 and len(receiver.frames()) == 1 and receiver.frames()[0].height == 272,
           f"{stats.malformed} malformed, complete heights {stats.heights}")


def case_video_packet_index_limit():
    receiver = sr.VideoReceiver()
    for index, size in ((580, 388), (580, 389), (581, 1), (32767, 1)):
        header = struct.pack("<HHHHBBH", 1, 1, 0x8000 | index, 384, 136, 4, 2)
        receiver.feed(header + bytes(size), 0)
    expect(receiver.snapshot().malformed == 3, f"{receiver.snapshot().malformed} oversized pictures refused")


def case_video_packet_counter_restart():
    for last, expected in ((40011, 0), (65000, 0), (1000, 0), (65535, 0), (65534, 1)):
        receiver = sr.VideoReceiver()
        for frame, number, height in ((1, last, 272), (2, 0, 240), (3, 1, 240)):
            receiver.feed(se.picture_packets(ANY_CODE, frame, number, height)[0], frame * 0.02)
        stats = receiver.snapshot()
        expect((stats.sequence.missing, stats.sequence.last) == (expected, 1),
               f"from {last}: {stats.sequence.missing} missing, last {stats.sequence.last}")

    failures = []
    for last, missing in ((25000, 1), (40000, 1), (64800, 1), (65534, 2)):
        for order in ((1,), (1, 0)):
            receiver = sr.VideoReceiver()
            packets = se.picture_packets(bytes(1441), 2, 0, 240)
            start, = se.picture_packets(ANY_CODE, 1, last)
            end, = se.picture_packets(ANY_CODE, 3, 2, 240)
            feed_all(receiver, [start, *(packets[i] for i in order), end])
            seq = receiver.snapshot().sequence
            actual = seq.missing, seq.reordered, seq.last
            if actual != (missing, len(order) - 1, 2):
                failures.append(f"from {last}, order {order}: missing, reordered, last = {actual}")
    receiver = sr.VideoReceiver()
    for frame, number, height in ((1, 64800, 272), (1, 0, 0), (2, 2, 240)):
        receiver.feed(se.picture_packets(ANY_CODE, frame, number, height)[0], 0)
    seq = receiver.snapshot().sequence
    if (seq.missing, seq.last) != (1, 2):
        failures.append(f"zero lines: {seq.missing} missing, last {seq.last}")
    expect(not failures, "\n".join(failures))


def case_video_frames_after_a_long_pause():
    receiver = sr.VideoReceiver()
    for frame, now in ((10, 0), (32778, 660), (32779, 660.02), (32782, 660.08), (32780, 660.09)):
        receiver.feed(se.picture_packets(ANY_CODE, frame, frame & 255)[0], now)
    expect(list(receiver.frame_numbers) == [0, 1, 2, 5] and receiver.snapshot().frames_skipped == 2,
           f"frame indices {list(receiver.frame_numbers)}, skipped {receiver.snapshot().frames_skipped}")


def case_video_rates():
    def run(step, interval_s, count, start=0):
        receiver = sr.VideoReceiver()
        for index in range(count):
            for packet in se.picture_packets(ANY_CODE, start + index * step, index, 240):
                receiver.feed(packet, index * interval_s)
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


def case_video_malformed_is_counted():
    receiver = sr.VideoReceiver()
    good, = se.picture_packets(ANY_CODE, 1)

    def changed(at, value):
        return good[:at] + value + good[at + len(value):]

    full, = se.picture_packets(bytes(1440), 1)
    bad = (changed(6, struct.pack("<H", 320)), changed(10, struct.pack("<H", 1)), changed(10, struct.pack("<H", 3)),
           changed(9, b"\x08"), changed(8, b"\x89"), changed(4, struct.pack("<H", 0)), good[:12],
           full + b"\0", b"\x00" * 7, b"")
    for index, packet in enumerate(bad):
        receiver.feed(packet, index)
    stats = receiver.snapshot()
    expect(stats.malformed == len(bad) and stats.frames_complete == 0,
           f"malformed packets: {stats.malformed} of {len(bad)}, errors {stats.errors}")


def case_late_ended_frame():
    receiver = sr.VideoReceiver()
    for packet in se.picture_packets(ANY_CODE, 1, 0, 0):
        receiver.feed(packet, 0.0)
    receiver.feed(se.picture_packets(bytes(2000), 1, 1)[0], 0.01)
    for packet in se.picture_packets(ANY_CODE, 2, 2):
        receiver.feed(packet, 0.02)
    stats = receiver.snapshot()
    expect(stats.frames_ended_early == 1 and stats.frames_partial == 0 and stats.frames_complete == 1,
           f"late ended frame: early {stats.frames_ended_early}, partial {stats.frames_partial}")


def case_late_retired_frame():
    receiver = sr.VideoReceiver()
    first = se.picture_packets(bytes(4000), 1, 0)
    for packet in first[:-1]:
        receiver.feed(packet, 0.0)
    for packet in se.picture_packets(ANY_CODE, 2, 3):
        receiver.feed(packet, 0.02)
    receiver.feed(first[-1], 0.03)
    # A reopened frame 1 would be retired a second time by the next complete frame.
    for packet in se.picture_packets(ANY_CODE, 3, 4):
        receiver.feed(packet, 0.04)
    stats = receiver.snapshot()
    expect(stats.frames_partial == 1 and stats.frames_complete == 2,
           f"late packet of a partial frame: partial {stats.frames_partial}, complete {stats.frames_complete}")


def case_sixty_byte_video_packet():
    """A coded packet of 60 bytes is a picture, not a palette."""
    receiver = sr.VideoReceiver()
    packet, = se.picture_packets(bytes(48), 1)
    expect(len(packet) == sr.PALETTE_PACKET_BYTES, "the test packet is not 60 bytes")
    receiver.feed(packet, 0.0)
    receiver.feed(palette_datagram(1, [(i, i, i) for i in range(16)]), 0.0)
    stats = receiver.snapshot()
    expect(stats.palette_packets == 1 and stats.frames_complete == 1 and stats.malformed == 0,
           f"palette packets {stats.palette_packets}, frames {stats.frames_complete}")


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
        sink.feed(silent_block(number), number * 0.008)
    size = len(silent_block(0))
    expect(sr.rate_text(sink.snapshot()) == f"125 packets/s, {125 * size * 8 / 1e6:.2f} Mbit/s",
           sr.rate_text(sink.snapshot()))
    expect(abs(sink.snapshot().block_rate - 125) < 0.01, "blocks a second")
    expect(sr.link_rate(sr.VideoStats()) == (0.0, 0.0), "a stream without packets has a rate")


def case_gap_positions():
    stats = sr.SequenceStats()
    for number in (0, 1, 4, 5, 7):
        stats.note(number)
    expect(stats.gaps == [(2, 2), (6, 1)] and stats.last == 7, f"gaps {stats.gaps}, last {stats.last}")
    receiver = sr.VideoReceiver()
    packets = se.picture_packets(bytes(14000), 3)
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
    receiver.feed(silent_block(0), started + 0.5)
    receiver.feed(silent_block(1), started + 0.6)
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


def feed_all(receiver, packets, spacing=0.008):
    for index, packet in enumerate(packets):
        receiver.feed(packet, index * spacing, "192.0.2.9")
    return receiver.snapshot()


def interleaved(pairs):
    return [value for pair in pairs for value in pair]


def case_audio_wifi_modes():
    """Mono and stereo blocks in turn: the samples stay pairs, and a mono block is on both sides."""
    stereo = se.sound_stereo()[:384]
    near = se.sound_mono()[:384]
    for half in (False, True):
        # The filter of 24 kHz carries a few pairs over into the next block, so each kind lasts two blocks.
        source = (stereo * 2 + [(left, left) for left, _ in near] * 2 if half else stereo + near) * 2
        packets = se.encode_sound(source, half=half)
        pairs = se.half_rate(source) if half else source
        size = 192 if half else 384
        expected, monos = [], 0
        for at in range(0, len(pairs), size):
            block = pairs[at:at + size]
            if all(abs(r - left) <= 4 for left, r in block):
                block = [((left + r) >> 1,) * 2 for left, r in block]
                monos += 1
            expected += block
        receiver = sr.AudioReceiver("wifi", keep_samples=len(expected))
        stats = feed_all(receiver, packets)
        expect(stats.malformed == 0 and stats.sequence.missing == 0, f"half {half}: {stats}")
        expect(monos > 0 and stats.mono_packets == monos, f"half {half}: {stats.mono_packets} mono of {monos}")
        expect(receiver.rate_hz == (24000 if half else 48000), "rate")
        expect(list(receiver.samples) == interleaved(expected), f"half {half}: samples differ")
        expect(list(receiver.mono_samples) == [(left + r) >> 1 for left, r in expected], "mono samples")


def case_audio_wifi_divided_and_lost():
    loud = se.sound_divided() * 4
    quiet = se.sound_stereo()[:384]
    source = quiet + loud[:384] + quiet
    packets = se.encode_sound(source, "stereo")
    expect(len(packets) == 4 and packets[1][:2] == packets[2][:2], "the second block is not divided")
    cut = 2 * packets[2][3]
    for label, lost, gap, missing in (("the first half of a divided block", 1, (384, 384 + cut), 1),
                                      ("its second half", 2, (384 + cut, 768), 1),
                                      ("a whole block", 0, (0, 0), 0),
                                      ("the block after the first", 3, (0, 0), 0)):
        receiver = sr.AudioReceiver("wifi", keep_samples=len(source))
        stats = feed_all(receiver, packets[:lost] + packets[lost + 1:])
        if lost in (0, 3):
            continue
        expected = list(source)
        expected[gap[0]:gap[1]] = [(0, 0)] * (gap[1] - gap[0])
        expect(stats.malformed == 0 and stats.sequence.missing == missing and stats.sequence.reordered == 0,
               f"{label} lost: {stats.sequence}")
        expect(list(receiver.samples) == interleaved(expected), f"{label} lost: the gap is not in its place")
    # A whole block, both packets of the divided one.
    receiver = sr.AudioReceiver("wifi", keep_samples=len(source))
    stats = feed_all(receiver, [packets[0], packets[3]])
    expect(stats.sequence.missing == 1 and stats.sequence.gap_events == 1, f"a whole block lost: {stats.sequence}")
    expect(list(receiver.samples) == interleaved(quiet + [(0, 0)] * 384 + quiet), "a lost block is not silent")
    receiver = sr.AudioReceiver("wifi", keep_samples=len(source))
    stats = feed_all(receiver, packets)
    expect(stats.sequence.missing == 0 and stats.sequence.received == 3 and stats.datagrams == 4,
           f"a divided block counts once: {stats.sequence}")
    expect(list(receiver.samples) == interleaved(source), "the divided block differs")


def case_audio_invalid_split():
    stereo = se.encode_sound(se.sound_divided(), "stereo")
    loud = [((i % 2) * 65535 - 32768, (i // 2 % 2) * 65535 - 32768) for i in range(384)]
    third = se.encode_block(loud, "stereo")[0][0]
    third = third[:3] + b"\x0a" + third[4:]
    mono = silent_block(0, half=False)
    half, = se.encode_block([(0, 0)] * 192, "stereo", half=True)[0]
    for label, packet in (("mono second half", mono[:3] + b"\x01" + mono[4:]),
                          ("24 kHz second half", half[:3] + b"\x01" + half[4:-1]),
                          ("second half that needs a third", third)):
        must_fail(label, lambda: sr.decode_sound(packet))
    receiver = sr.AudioReceiver("wifi", keep_samples=384)
    receiver.feed(stereo[0], 0)
    receiver.feed(half, 0)
    expect(receiver.rate_hz == 48000 and not receiver.mono, "a same-block packet changed the format")
    receiver.feed(stereo[1], 0)
    expect(receiver.snapshot().samples == 768, "the valid second packet did not close the block")


def case_audio_lost_and_limits():
    """A half block that is lost after a longer gap, and a gap longer than the samples that are kept."""
    packets = se.encode_sound(se.sound_divided() * 6, "stereo")
    receiver = sr.AudioReceiver("wifi", keep_samples=500)
    stats = feed_all(receiver, [packets[0], packets[1], packets[8], packets[10]])
    expect((stats.sequence.missing, stats.sequence.largest_gap) == (4, 3), f"{stats.sequence}")
    expect(len(receiver.samples) == 2 * 500, f"{len(receiver.samples) // 2} pairs kept of 500")


def case_audio_block_numbers():
    """The rule of the document for a block number: next or a gap, late, or a stream that starts afresh."""
    packet = silent_block(0, half=False)[2:]

    def feed(*numbers):
        receiver = sr.AudioReceiver("wifi", keep_samples=10 ** 6)
        for index, number in enumerate(numbers):
            receiver.feed(struct.pack("<H", number & 0xFFFF) + packet, index * 0.008)
        sequence = receiver.snapshot().sequence
        return sequence.missing, sequence.reordered, len(receiver.samples) // 2 // 384

    for label, numbers, expected in (
            ("250 ahead is a gap", (1000, 1250), (249, 0, 251)),
            ("251 ahead starts afresh", (1000, 1251), (0, 0, 2)),
            ("16 behind is late", (1000, 984, 1001), (0, 1, 2)),
            ("17 behind starts afresh", (1000, 983, 984), (0, 0, 3)),
            ("a gap after a fresh start counts", (1000, 10, 12), (1, 0, 4)),
            ("a wrap", (65535, 0, 1), (0, 0, 3)),
            ("a restart from 109", (*range(100, 110), *range(50)), (0, 0, 60)),
            ("a restart late in a stream", (40000, 0, 1), (0, 0, 3))):
        expect(feed(*numbers) == expected, f"{label}: (missing, late, blocks kept) {feed(*numbers)}, not {expected}")


def case_audio_unknown_format():
    packets = se.encode_sound(se.sound_stereo() * 2, "stereo")
    unknown = packets[1][:2] + bytes([0x30]) + b"\xff" * 5
    receiver = sr.AudioReceiver("wifi", keep_samples=10000)
    stats = feed_all(receiver, [packets[0], unknown, packets[2]])
    expect(stats.unknown_format == 1 and stats.malformed == 0 and stats.sequence.missing == 0, f"{stats}")
    expect(list(receiver.samples[768:1536]) == [0] * 768 and len(receiver.samples) == 2304,
           "a packet of an unknown format is not one block of silence")
    # Nothing but the number and the format of such a packet is known: rate and block length stay.
    packets = se.encode_sound(se.sound_stereo() * 2, "stereo", half=True)
    receiver = sr.AudioReceiver("wifi", keep_samples=10000)
    feed_all(receiver, [packets[0], packets[1][:2] + bytes([0x30]) + b"\xff" * 5])
    expect(receiver.rate_hz == 24000 and len(receiver.samples) == 2 * 2 * 192,
           f"at 24 kHz: {receiver.rate_hz} Hz, {len(receiver.samples) // 2} pairs")


def case_wrong_length_precedes_unknown_format():
    receiver = sr.AudioReceiver("wifi")
    for size in (4, 770, 1441):
        receiver.feed(b"\x17\x00\x20" + bytes(size - 3), 0)
    stats = receiver.snapshot()
    expect((stats.malformed, stats.unknown_format, stats.sequence.last) == (3, 0, None),
           f"{stats.malformed} malformed, {stats.unknown_format} unknown, last {stats.sequence.last}")


def case_audio_malformed_and_wired():
    receiver = sr.AudioReceiver("wifi")
    good, = se.encode_sound(se.sound_mono()[:384])
    bad = (good[:-2], good + b"\0", good[:2] + bytes([good[2] | 2]) + good[3:], good[:3] + b"\xc0" + good[4:],
           b"\x00", good[:4], bytes(1441), se.encode_block([(40000, 40000)] * 384, "mono")[0][0])
    for packet in bad:
        receiver.feed(packet, 0.0)
    expect(receiver.snapshot().malformed == len(bad), f"malformed audio: {receiver.snapshot().errors}")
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
    with sr.UdpReceiver(video, name="video") as vrx, sr.UdpReceiver(audio, name="audio") as arx:
        with sr.UdpReceiver(sr.AudioReceiver("wifi"), accept=["203.0.113.5"], name="filtered") as frx:
            sender = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                for packet in se.picture_packets(vectors("picture")["dot"][1], 0, 0, 240):
                    sender.sendto(packet, ("127.0.0.1", vrx.port))
                for number in range(10):
                    sender.sendto(silent_block(number), ("127.0.0.1", arx.port))
                sender.sendto(silent_block(0), ("127.0.0.1", frx.port))
            finally:
                sender.close()
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline and not (
                    video.snapshot().frames_complete and audio.snapshot().datagrams == 10
                    and frx.foreign):
                time.sleep(0.01)
            expect(video.snapshot().frames_complete == 1 and video.frames()[0].indices == se.picture_dot()[:240 * 384],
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
    for packet in wired_datagrams(1, picture(240, 2), 0):
        receiver.feed(packet, 0.0)
    expect(len(seen) == 61 and seen[0] == 4 and receiver.snapshot().malformed == 1,
           f"the tap saw {len(seen)} datagrams")


def case_time_of_arrival():
    """A packet has the time at which it arrived, also when the thread reads it later."""
    seen = []
    udp = sr.UdpReceiver(SimpleNamespace(feed=lambda _data, now, _sender: seen.append(now)))
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as out:
        sent = []
        for _ in range(3):
            sent.append(time.monotonic())
            out.sendto(b"late", ("127.0.0.1", udp.port))
            time.sleep(0.1)
        with udp:
            deadline = time.monotonic() + 2.0
            while len(seen) < 3 and time.monotonic() < deadline:
                time.sleep(0.01)
    late = [now - at for now, at in zip(seen, sent, strict=True)]
    expect(all(-0.002 < delay < 0.05 for delay in late), f"packets are stamped {late} s after they were sent")


def case_packets_this_computer_drops():
    """Datagrams that find the buffer of the socket full are counted, so that they are not held against the device."""
    seen = []
    udp = sr.UdpReceiver(SimpleNamespace(feed=lambda data, _now, _sender: seen.append(data)))
    udp._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as out:
        for _ in range(50):
            out.sendto(bytes(780), ("127.0.0.1", udp.port))
        with udp:
            time.sleep(0.2)
            out.sendto(b"last", ("127.0.0.1", udp.port))
            time.sleep(0.2)
    expect(seen and seen[-1] == b"last" and udp.overflowed == 51 - len(seen) > 0,
           f"{len(seen)} of 51 datagrams arrived, {udp.overflowed} counted as dropped")


def case_receiving_beside_a_computation():
    """4,000 datagrams a second arrive in time while the main thread computes."""
    sender = ("import socket, sys, time\ns = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)\nbegan = time.monotonic()\n"
              "for i in range(4000):\n    s.sendto(bytes(780), ('127.0.0.1', int(sys.argv[1])))\n"
              "    time.sleep(max(0, began + i / 4000 - time.monotonic()))\n")
    seen = []
    with sr.UdpReceiver(SimpleNamespace(feed=lambda data, _now, _sender: seen.append(data))) as udp:
        with subprocess.Popen([sys.executable, "-c", sender, str(udp.port)]) as process:
            while process.poll() is None:
                sum(i * i for i in range(20000))
        at_the_end = len(seen)
    expect(at_the_end >= 3900, f"{at_the_end} of 4000 datagrams were read when the last one was sent")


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
    silent = silent_block(0)

    def losses(*events: tuple[str, float]) -> tuple[int, int]:
        """Missing and unexplained packets of a stream of one packet every 8 ms with these events,
        the same for sound and pictures.

        ("pause", s) holds the next packet back, ("lose", n) skips n numbers and ("run", s) sends for s seconds.
        """
        audio, video, now, number = sr.AudioReceiver("wifi"), sr.VideoReceiver(), 0.0, 0
        picture = se.picture_packets(vectors("picture")["dot"][1], 1, 0)[0]
        for kind, value in (("run", 2.0), *events, ("run", 2.0)):
            if kind == "pause":
                now += value
            elif kind == "lose":
                number += int(value)
            else:
                for _ in range(round(value / 0.008)):
                    audio.feed(struct.pack("<H", number) + silent[2:], now)
                    video.feed(struct.pack("<HH", number, number) + picture[4:], now)
                    now, number = now + 0.008, number + 1
        stats, pictures = audio.snapshot(), video.snapshot()
        found = stats.sequence.missing, stats.unexplained_missing
        expect((pictures.sequence.missing, pictures.unexplained_missing) == found,
               f"sound {found}, pictures {pictures.sequence.missing, pictures.unexplained_missing}")
        return found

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
    ("the picture vectors decode, and the encoder of the tests gives them", case_picture_vectors),
    ("the sound vectors decode: stereo, mono and a divided block", case_sound_vectors),
    ("the examples and the decoders of doc/stream_formats.md", case_document),
    ("video frames assemble in PAL and NTSC and are decoded when read", case_video_frames_and_lines),
    ("pictures of a recording are decoded in several processes", case_pictures_decode_after_the_recording),
    ("a lost packet at the start, in the middle or at the end keeps the lines before it", case_video_lost_packets),
    ("a picture that ended before its second line leaves the canvas", case_video_ended_before_its_second_line),
    ("a zero-line picture repeats the frame number", case_zero_lines_repeat_the_frame_number),
    ("a zero-line picture expires before its frame number wraps", case_zero_lines_before_frame_wrap),
    ("the canvas after a lost packet", case_video_canvas_after_a_lost_packet),
    ("several short pictures leave the lower lines in place", case_video_canvas_after_several_early_ends),
    ("receiving lossy PAL and NTSC pictures leaves decoding to the canvas", case_video_canvas_defers_decode),
    ("a packet past the end of a picture is malformed and completes nothing", case_video_packet_past_the_end),
    ("a conflicting last packet cannot change the end of a picture", case_two_last_packets),
    ("coded picture packets fit the format size limit", case_video_packet_index_limit),
    ("a Wi-Fi video packet counter restart does not count as loss", case_video_packet_counter_restart),
    ("frame numbers resume after a long pause", case_video_frames_after_a_long_pause),
    ("frame rate from arrival times and frame numbers", case_video_rates),
    ("malformed video packets are counted, not raised", case_video_malformed_is_counted),
    ("a picture that the device ended early is counted apart", case_video_early_end),
    ("late packets cannot reopen a frame that ended early", case_late_ended_frame),
    ("a late packet cannot reopen a frame that was retired as partial", case_late_retired_frame),
    ("palette packets and their generations", case_palette_packets),
    ("a coded video packet of 60 bytes is not a palette", case_sixty_byte_video_packet),
    ("packet number gaps are counted as packets and as events", case_sequence_gaps),
    ("packets a second and Mbit/s of a stream", case_link_rate),
    ("the place of every gap and a lost last video packet are known", case_gap_positions),
    ("audio measurement includes initial and trailing silence", case_audio_measurement_edges),
    ("Wi-Fi probe skips only unsupported features or link down", case_wifi_probe_errors),
    ("mono and stereo blocks in turn, at 48 and 24 kHz", case_audio_wifi_modes),
    ("a divided block and lost packets leave silence in their place", case_audio_wifi_divided_and_lost),
    ("only stereo at 48 kHz can be split, into two packets", case_audio_invalid_split),
    ("lost halves of divided blocks and the limit of the kept samples", case_audio_lost_and_limits),
    ("block numbers: a gap up to 250 ahead, late up to 16 behind, a fresh start otherwise", case_audio_block_numbers),
    ("a sound packet of an unknown format is a block of silence", case_audio_unknown_format),
    ("wrong lengths are dropped before checking the sound format", case_wrong_length_precedes_unknown_format),
    ("malformed Wi-Fi audio and wired audio", case_audio_malformed_and_wired),
    ("the socket thread feeds the receivers", case_udp_receiver),
    ("a packet has its time of arrival, not that of its reading", case_time_of_arrival),
    ("datagrams that this computer drops are counted", case_packets_this_computer_drops),
    ("4,000 datagrams a second beside a computation", case_receiving_beside_a_computation),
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
        linux_sockets = {case_time_of_arrival: "SO_TIMESTAMPNS", case_packets_this_computer_drops: "SO_RXQ_OVFL"}
        for label, case in CASES:
            if sys.platform != "linux" and case in linux_sockets:
                check_start(label)
                check_skip(f"{linux_sockets[case]} requires Linux")
            else:
                with check(label):
                    case()
    except Failure as exc:
        suite_fail(NAME, str(exc))
        return 1
    suite_ok(NAME)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
