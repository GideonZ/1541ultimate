#!/usr/bin/env python3
"""Unit test for stream_compare: synthetic recordings of both interfaces, made with the encoders of the
tests, one with nothing wrong and then each with one planted error that the comparison has to find."""

from __future__ import annotations

import functools
import random
import struct
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_compare as sc  # noqa: E402
import stream_encoder as se  # noqa: E402
from report import Failure, check, detail, suite_fail, suite_ok  # noqa: E402

NAME = "stream-compare"

WIRED_PAIRS = sc.WIRED_PAIRS


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


def found(comparison: sc.Comparison, *words: str) -> None:
    """The comparison has to fail, and its message has to name the place."""
    try:
        comparison.check()
    except Failure as exc:
        expect(all(word in str(exc) for word in words), f"the failure does not say {words}: {exc}")
        detail(f"found: {str(exc)[:150]}")
        return
    raise Failure(f"the planted error was not found: {comparison}")


# -------------------------------------------------------------------- video --


def frame_picture(number: int) -> bytes:
    """A picture of its own for every frame number: 240 lines of one colour with a mark."""
    pixels = bytearray([number % 7]) * (384 * 240)
    pixels[number * 50:number * 50 + 8] = b"\x0f" * 8
    return bytes(pixels)


def wired_video(numbers, renumber: int | None = None, lines: int = 240) -> list[bytes]:
    """The wired packets of the pictures of `numbers`, as frame `renumber` when that is given."""
    packets = []
    for number in numbers:
        pixels = frame_picture(number) + bytes(384 * (lines - 240))
        for line in range(0, lines, 4):
            packed = bytes(a | b << 4 for a, b in zip(pixels[line * 384:(line + 4) * 384:2],
                                                     pixels[line * 384 + 1:(line + 4) * 384:2], strict=True))
            packets.append(struct.pack("<HHHHBBH", len(packets), number if renumber is None else renumber, line | (0x8000 if line == lines - 4 else 0),
                                       384, 4, 4, 0) + packed)
    return packets


@functools.lru_cache
def coded(pixels: bytes) -> bytes:
    return se.encode_picture(pixels)


def wifi_video(numbers, distance: int = 0, spoil: tuple[int, int] | None = None) -> list[bytes]:
    packets = []
    for number in numbers:
        pixels = bytearray(frame_picture(number)) + bytes(384 * 32)
        if spoil and number == spoil[0]:
            pixels[spoil[1]] ^= 1
        packets += se.picture_packets(coded(bytes(pixels)), number - distance, len(packets), 240)
    return packets


def case_video() -> None:
    wired = wired_video(range(10, 16))
    for distance in (0, 2):
        result = sc.compare_video(wired, wifi_video((11, 13, 14), distance))
        result.check()
        expect((result.compared, result.offset) == (3, distance), f"{result}")
    found(sc.compare_video(wired, wifi_video((11, 13, 14), spoil=(13, 100 * 384 + 7))),
          "frame 13", "1 pixels differ", "x 7 y 100")
    found(sc.compare_video(wired, []), "nothing was compared")
    found(sc.compare_video([], wifi_video((11,))), "nothing was compared")
    found(sc.compare_video(wired_video((100,)), wifi_video((11,))), "1 wrong of 1 compared")


def case_video_cut_by_the_stop() -> None:
    """A stop cuts the picture under way after any line. Cut at 240 lines, it looks like a whole one of NTSC."""
    wired = wired_video(range(10, 24), lines=272)
    for cut in (23, 13):
        wifi: list[bytes] = []
        for number in range(11, 24):
            wifi += se.picture_packets(coded(frame_picture(number) + bytes(384 * 32)), number, len(wifi),
                                       240 if number == cut else 272)
        result = sc.compare_video(wired, wifi)
        if cut == 13:
            found(result, "frame 13: 240 lines, wired 272")
        else:
            result.check()
            expect((result.compared, result.incomplete, result.received) == (12, 1, 13), f"{result}")


def case_video_unreadable() -> None:
    wired: list[bytes] = []
    for number in range(20):
        wired += wired_video((3,), number)
    pictures = [wifi_video((3,), 3 - number) for number in range(20)]

    def compare(spoil, count: int) -> sc.Comparison:
        return sc.compare_video(wired, [packet for number, packets in enumerate(pictures)
                                        for packet in (spoil(packets) if number < count else packets)])

    def malformed(packets):
        return [p[:9] + b"\x05" + p[10:] for p in packets]

    found(compare(malformed, 18), "malformed")
    found(compare(malformed, 1), "malformed")
    # A picture that ended early is not complete, so it cannot be compared.
    def early(packets):
        return [p[:8] + bytes((50,)) + p[9:] for p in packets]

    result = compare(early, 1)
    result.check()
    expect((result.compared, result.received, result.incomplete) == (19, 20, 1), f"{result}")
    compare(early, 2).check()      # 90% compared is enough
    found(compare(early, 3), "17 of 20")
    result = compare(malformed, 12)
    expect(result.wrong == 12, f"{result.wrong} of 12 malformed packets counted")
    # The recording ends inside the last picture.
    result = sc.compare_video(wired, compare_packets(pictures[:19]) + se.picture_packets(bytes(2000), 99)[:-1])
    expect((result.compared, result.received, result.incomplete) == (19, 20, 1), f"open at the end: {result}")


def compare_packets(pictures: list[list[bytes]]) -> list[bytes]:
    return [packet for packets in pictures for packet in packets]


def case_video_numbering() -> None:
    """Frame numbers that differ by a fixed distance, and pictures that do not tell the distance."""
    wired = wired_video(range(10, 30))
    for distance in (-8, 8, 0x8000 - 1, -5000):
        result = sc.compare_video(wired, wifi_video((20, 21), distance))
        result.check()
        expect((result.compared, result.offset) == (2, distance), f"distance {distance}: {result}")
    still: list[bytes] = []
    for number in range(10, 30):
        still += wired_video((3,), number)
    result = sc.compare_video(still, [p for n in (19, 20) for p in wifi_video((3,), 3 - n)])
    expect((result.compared, result.offset) == (2, 0), f"a still picture: {result}, distance {result.offset}")
    taller = se.picture_packets(coded(frame_picture(12) + bytes(384 * 32)), 12)
    found(sc.compare_video(wired, taller), "frame 12", "272 lines, wired 240")
    full = [struct.pack("<HHHHBBH", line // 4, 12, line | (0x8000 if line == 268 else 0), 384, 4, 4, 0) + bytes(768)
            for line in range(0, 272, 4)]
    shorter = se.picture_packets(coded(bytes(384 * 272)), 12, 0, 240)
    found(sc.compare_video(full, shorter), "frame 12", "240 lines, wired 272")


# -------------------------------------------------------------------- audio --


def noise(count: int, spread: int = 3000, sides: int | None = None, seed: int = 7) -> list[tuple[int, int]]:
    """Random pairs; `sides` limits the difference of right and left."""
    rng = random.Random(seed)
    out = []
    for _ in range(count):
        left = rng.randint(-spread, spread)
        out.append((left, rng.randint(-spread, spread) if sides is None else left + rng.randint(-sides, sides)))
    return out


def wired_audio(pairs) -> list[bytes]:
    return [struct.pack("<H", at // WIRED_PAIRS)
            + b"".join(struct.pack("<hh", *pair) for pair in pairs[at:at + WIRED_PAIRS])
            for at in range(0, len(pairs) - WIRED_PAIRS + 1, WIRED_PAIRS)]


BLOCKS = 8


def recording(mode: str, half: bool, lead: int = 500, sides: int | None = None, spoil: int | None = None,
              spoil_side: int = 0, tolerance: int = sc.AUTO_TOLERANCE, spoil_by: int = 3) -> sc.Comparison:
    """Wired sound, and the Wi-Fi sound of the same from `lead` pairs later on."""
    length = BLOCKS * se.SOUND_PAIRS
    source = noise(lead + length + 600, sides=sides)
    sent = source[lead:lead + length]
    heard = se.half_rate(sent) if half else list(sent)
    if spoil is not None:
        pair = list(heard[spoil])
        pair[spoil_side] += spoil_by
        if spoil_by == 1:       # both sides, so that the mean moves by one step too
            pair[1 - spoil_side] += 1
        heard[spoil] = tuple(pair)
    size = se.SOUND_PAIRS // (2 if half else 1)
    wifi = []
    for block in range(BLOCKS):
        wifi += se.encode_block(heard[block * size:(block + 1) * size], mode, tolerance, 40 + block, half)[0]
    return sc.compare_audio(wired_audio(source), wifi, mode, 24000 if half else 48000)


def case_audio_stereo() -> None:
    result = recording("stereo", False)
    result.check()
    expect(result.compared == BLOCKS * 384, f"{result}")
    found(recording("stereo", False, spoil=1000, spoil_side=1), "block 42 pair 232 right")
    found(recording("stereo", False, spoil=5, spoil_side=0), "block 40 pair 5 left")


def case_audio_mono() -> None:
    recording("mono", False).check()
    found(recording("mono", False, spoil=1000), "block 42 pair 232 mono")
    result = recording("auto", False, sides=sc.AUTO_TOLERANCE)
    result.check()
    # A device that calls a block mono although its sides are 2 further apart than allowed.
    found(recording("auto", False, sides=sc.AUTO_TOLERANCE + 2, tolerance=sc.AUTO_TOLERANCE + 2), "mono: ")
    # One step beside the mean, although it is close to both sides.
    found(recording("auto", False, sides=2, spoil=1000, spoil_by=1), "block 42 pair 232 mono")
    wrong_mode = sc.compare_audio(wired_audio(noise(2000, sides=2)),
                                  se.encode_sound(noise(384, sides=2), "auto"), "stereo")
    found(wrong_mode, "mono in a stereo stream")


def case_audio_half_rate() -> None:
    for lead in (500, 501):
        for mode, sides in (("stereo", None), ("mono", None), ("auto", 3)):
            result = recording(mode, True, lead, sides=sides)
            result.check()
            expect(result.compared == BLOCKS * 192 - sc.FILTER_START, f"lead {lead}, {mode}: {result}")
        found(recording("stereo", True, lead, spoil=400, spoil_side=1), "block 42 pair 16 right")


def case_audio_wrong_stream() -> None:
    """A stream that is not the one asked for, and a wired recording that does not cover the Wi-Fi one."""
    source = noise(2000)
    wired = wired_audio(source)
    stereo = se.encode_sound(source[:768], "stereo")
    found(sc.compare_audio(wired, stereo, "mono"), "stereo in a mono stream")
    found(sc.compare_audio(wired, stereo, "stereo", 24000), "not at 24000 Hz")
    # One side as the mono sample of `auto`: right for that side, too far from the other.
    apart = [(left, left + (sc.AUTO_TOLERANCE + 2) * (384 <= at < 768)) for at, (left, _) in enumerate(source)]
    found(sc.compare_audio(wired_audio(apart), se.encode_sound([(left, left) for left, _ in apart[:768]], "auto"),
                           "auto"), "mono: ")
    found(sc.compare_audio(wired_audio(source[:384]), se.encode_sound(source[:1920], "stereo"), "stereo"),
          "only 384 of 1920")


def case_audio_disorder() -> None:
    """Packets out of order, a first block that is wrong throughout, and samples at the limits of 16 bits."""
    source = noise(4000)
    blocks = se.encode_sound(source[:3072], "stereo")
    result = sc.compare_audio(wired_audio(source), [blocks[1], blocks[0], *blocks[2:]], "stereo")
    result.check()
    expect(result.compared == 3072, f"reordered: {result}")
    wrong = se.encode_sound(noise(384, seed=8), "stereo") + blocks[1:]
    result = sc.compare_audio(wired_audio(source), wrong, "stereo")
    expect(result.offset == 0 and result.compared == 3072 and result.wrong == 384, f"a wrong first block: {result}")
    loud = noise(2000, spread=32767)
    result = sc.compare_audio(wired_audio(loud), se.encode_sound(loud[:1536], "stereo", half=True), "stereo", 24000)
    result.check()


def case_loss() -> None:
    """What did not arrive cannot be compared: it is reported, and a stream that lost half of itself fails."""
    source = noise(4600)
    blocks = se.encode_sound(source[:3840], "stereo")
    result = sc.compare_audio(wired_audio(source), blocks[:4] + blocks[6:], "stereo")
    result.check()
    expect("2 of 10 packets lost" in str(result), f"{result}")
    found(sc.compare_audio(wired_audio(source), [*blocks[:4], blocks[9]], "stereo"), "5 of 10 packets lost")
    found(sc.compare_audio(wired_audio(source), [blocks[0], blocks[9]], "stereo"), "8 of 10 packets lost")
    source = se.sound_divided() * 5
    divided = se.encode_sound(source, "stereo")
    result = sc.compare_audio(wired_audio(source), divided[:3] + divided[4:], "stereo")
    expect((result.sent, result.lost) == (10, 1), f"lost second half: {result}")
    wired, wifi = wired_video(range(10, 22)), [wifi_video((n,), 0) for n in range(10, 22)]
    numbered = [struct.pack("<H", at) + packet[2:] for at, packet in enumerate(compare_packets(wifi))]
    result = sc.compare_video(wired, numbered[:3] + numbered[4:])
    result.check()
    expect(result.lost == 1, f"{result}")
    found(sc.compare_video(wired, [numbered[0], numbered[-1]]), "packets lost")


def case_audio_nothing() -> None:
    source = noise(5000)
    found(sc.compare_audio(wired_audio(source), [], "stereo"), "nothing was compared")
    found(sc.compare_audio([], se.encode_sound(source[:768], "stereo"), "stereo"), "nowhere in the wired stream")
    silent = [(0, 0)] * 3000
    found(sc.compare_audio(wired_audio(silent), se.encode_sound(silent[:768]), "auto"), "different values")
    found(sc.compare_audio(wired_audio(source), se.encode_sound(noise(768, seed=8), "stereo"), "stereo"),
          "nowhere in the wired stream")


CASES = (
    ("pictures: equal ones pass, one wrong pixel is found, nothing compared fails", case_video),
    ("the last picture of a stream, cut by its stop", case_video_cut_by_the_stop),
    ("pictures: a malformed packet fails, and so does comparing fewer than 90% of them", case_video_unreadable),
    ("stereo sound: equal samples pass, one wrong sample is found", case_audio_stereo),
    ("mono sound: the mean passes; a wrong mean or too wide a mono block is found", case_audio_mono),
    ("24 kHz sound at both alignments", case_audio_half_rate),
    ("pictures: the distance of the frame numbers, and another number of lines", case_video_numbering),
    ("sound of the wrong mode or rate, and a short wired recording", case_audio_wrong_stream),
    ("sound out of order, with a wrong first block, and at full level", case_audio_disorder),
    ("sound with nothing to compare fails", case_audio_nothing),
    ("lost packets are counted, and a stream that lost most of them fails", case_loss),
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
