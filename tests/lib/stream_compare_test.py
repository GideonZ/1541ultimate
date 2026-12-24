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


def wired_video(numbers, renumber: int | None = None) -> list[bytes]:
    """The wired packets of the pictures of `numbers`, as frame `renumber` when that is given."""
    packets = []
    for number in numbers:
        pixels = frame_picture(number)
        for line in range(0, 240, 4):
            packed = bytes(a | b << 4 for a, b in zip(pixels[line * 384:(line + 4) * 384:2],
                                                     pixels[line * 384 + 1:(line + 4) * 384:2], strict=True))
            packets.append(struct.pack("<HHHHBBH", len(packets), number if renumber is None else renumber, line | (0x8000 if line == 236 else 0),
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
    found(sc.compare_video(wired_video((100,)), wifi_video((11,))), "nothing was compared")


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
    found(compare(early, 3), "17 of 20")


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
              spoil_side: int = 0, tolerance: int = 4) -> sc.Comparison:
    """Wired sound, and the Wi-Fi sound of the same from `lead` pairs later on."""
    length = BLOCKS * se.SOUND_PAIRS
    source = noise(lead + length + 600, sides=sides)
    sent = source[lead:lead + length]
    heard = se.half_rate(sent) if half else list(sent)
    if spoil is not None:
        pair = list(heard[spoil])
        pair[spoil_side] += 3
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
    result = recording("auto", False, sides=4)
    result.check()
    # A device that calls a block mono although its sides are 6 apart.
    found(recording("auto", False, sides=6, tolerance=6), "mono: ")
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
    ("pictures: a malformed packet fails, and so does comparing fewer than 90% of them", case_video_unreadable),
    ("stereo sound: equal samples pass, one wrong sample is found", case_audio_stereo),
    ("mono sound: the mean passes; a wrong mean or too wide a mono block is found", case_audio_mono),
    ("24 kHz sound at both alignments", case_audio_half_rate),
    ("sound with nothing to compare fails", case_audio_nothing),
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
