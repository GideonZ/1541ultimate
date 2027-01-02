"""Compare what arrived over Ethernet and over Wi-Fi at the same time.

Both take the datagrams of one stream as they arrived, for example from the `tap` of a receiver.
The wired stream is the reference: every Wi-Fi picture has to equal the wired picture of the same
frame, and every Wi-Fi sample has to follow from the wired samples of the same moment.
"""

from __future__ import annotations

import itertools
from collections import Counter
from dataclasses import dataclass, field

import stream_receiver as sr
from report import Failure
from stream_encoder import AUTO_TOLERANCE

WIRED_PAIRS = sr.WIRED_AUDIO_FRAMES     # sample pairs of a wired packet
# The filter from 48 to 24 kHz: output `i` is these taps over the input pairs up to `i`, plus half a step,
# shifted right by TAP_SHIFT. `back` is the number of pairs before `i`.
TAPS = ((0, 7), (2, -20), (4, 44), (6, -95), (8, 320), (9, 512), (10, 320), (12, -95), (14, 44), (16, -20),
        (18, 7))
TAP_SHIFT = 10
FILTER_START = 10       # pairs of the first block at 24 kHz that depend on the state before the stream
ANCHOR_PAIRS = 64
ANCHOR_VALUES = 16      # different values an anchor needs, to be found in one place only
ANCHORS = 6
MAX_REPORTS = 8
PICTURES_NEEDED = 0.9   # of the Wi-Fi pictures
ARRIVED_NEEDED = 0.5    # of the Wi-Fi packets between the first and the last


@dataclass
class Comparison:
    what: str
    compared: int = 0           # pictures, or sample pairs
    received: int = 0           # of the Wi-Fi stream
    wrong: int = 0
    reports: list[str] = field(default_factory=list)
    offset: int = 0             # wired frame number or pair minus that of Wi-Fi
    incomplete: int = 0         # Wi-Fi pictures with packets or lines missing
    needed: float = 0.5         # the share of the received that has to be compared
    lost: int = 0               # Wi-Fi packets between the first and the last that did not arrive
    sent: int = 0               # all of these

    @property
    def share(self) -> float:
        return self.compared / self.received if self.received else 0.0

    def __str__(self) -> str:
        text = f"{self.compared} of {self.received} {self.what} compared ({self.share:.1%})"
        return (text + (f", {self.incomplete} incomplete" if self.incomplete else "")
                + (f", {self.lost} of {self.sent} packets lost" if self.lost else ""))

    def count_lost(self, datagrams: list[bytes]) -> None:
        numbers = set(unwrap([int.from_bytes(data[:2], "little") for data in datagrams]))
        self.sent = max(numbers) - min(numbers) + 1 if numbers else 0
        self.lost = self.sent - len(numbers)

    def note(self, text: str) -> None:
        self.wrong += 1
        if len(self.reports) < MAX_REPORTS:
            self.reports.append(text)

    def check(self) -> None:
        """Failure for a wrong picture or sample, and when too little could be compared."""
        if self.wrong:
            raise Failure(f"{self.what}: {self.wrong} wrong of {self.compared} compared: "
                          + "; ".join(self.reports))
        if not self.compared:
            raise Failure(f"{self.what}: nothing was compared")
        if self.sent and self.sent - self.lost <= ARRIVED_NEEDED * self.sent:
            raise Failure(f"{self.what}: only {self}, more than {ARRIVED_NEEDED:.0%} have to arrive")
        if self.compared < self.needed * self.received:
            raise Failure(f"{self.what}: only {self}, at least {self.needed:.0%} are needed")


# -------------------------------------------------------------------- video --


def pictures(datagrams: list[bytes], result: Comparison, label: str) -> tuple[list[sr.Frame], int]:
    """The complete pictures of one video stream and the number of the others. Malformed packets are wrong."""
    receiver = sr.VideoReceiver()
    frames: list[sr.Frame] = []
    receiver.on_frame = frames.append
    for data in datagrams:
        receiver.feed(data, 0.0)
    stats = receiver.snapshot()
    for error in stats.errors:
        result.note(f"{label}: malformed packet: {error}")
    result.wrong += stats.malformed - len(stats.errors)
    return frames, stats.frames_partial + stats.frames_ended_early + receiver.open_frames()


def signed(distance: int) -> int:
    """The distance of two 16 bit numbers, from -32,768 to 32,767."""
    return (distance + 0x8000 & 0xFFFF) - 0x8000


def compare_video(wired: list[bytes], wifi: list[bytes]) -> Comparison:
    result = Comparison("pictures", needed=PICTURES_NEEDED)
    references = {frame.number: frame for frame in pictures(wired, result, "wired")[0]}
    received, result.incomplete = pictures(wifi, result, "Wi-Fi")
    result.received = len(received) + result.incomplete
    result.count_lost(wifi)
    # The stop of the stream cuts its last picture after any line, also after 240, the height of NTSC.
    if len(received) > 1 and received[-1].height < received[-2].height:
        received.pop()
        result.incomplete += 1
    sr.decode_frames(received)
    # Each stream counts its frames from a number of its own: the distance is the one most pictures agree on.
    numbers: dict[bytes, list[int]] = {}
    for number, frame in references.items():
        numbers.setdefault(bytes(frame.indices), []).append(number)
    votes: Counter = Counter()
    for frame in received:
        votes.update(signed(number - frame.number) for number in numbers.get(bytes(frame.indices), ()))
    if votes:
        result.offset = max(votes, key=lambda d: (votes[d], -abs(d)))
    elif references and received:       # no picture is right: compare the middle of both, to show what differs
        result.offset = signed(list(references)[len(references) // 2] - received[len(received) // 2].number)
    for frame in received:
        other = references.get((frame.number + result.offset) & 0xFFFF)
        if other is None:
            continue
        result.compared += 1
        got, expected = frame.indices, other.indices
        if got == expected:
            continue
        if len(got) != len(expected):
            result.note(f"frame {frame.number}: {frame.height} lines, wired {other.height}")
            continue
        different = [at for at, (a, b) in enumerate(zip(got, expected, strict=True)) if a != b]
        y, x = divmod(different[0], sr.PIXELS_PER_LINE)
        result.note(f"frame {frame.number}: {len(different)} pixels differ, first at x {x} y {y}: "
                    f"colour {got[different[0]]}, wired {expected[different[0]]}")
    return result


# -------------------------------------------------------------------- audio --


def unwrap(numbers: list[int]) -> list[int]:
    """16 bit packet or block numbers in arrival order to numbers that do not wrap."""
    out: list[int] = []
    for number in numbers:
        if not out:
            out.append(number)
            continue
        step = (number - out[-1]) & 0xFFFF
        out.append(out[-1] + (step if step < 0x8000 else step - 0x10000))
    return out


def wired_pairs(datagrams: list[bytes]) -> dict[int, tuple[int, int]]:
    """The pairs of a wired stream by their position."""
    packets = [sr.parse_wired_audio_packet(data) for data in datagrams]
    found = {}
    for number, packet in zip(unwrap([p.number for p in packets]), packets, strict=True):
        for i in range(WIRED_PAIRS):
            found[number * WIRED_PAIRS + i] = packet.samples[2 * i], packet.samples[2 * i + 1]
    return found


def half_rate_at_every_pair(pairs: dict[int, tuple[int, int]]) -> dict[int, tuple[int, int]]:
    """What the 24 kHz filter gives at each input pair, so that either alignment can be looked up."""
    reach = TAPS[-1][0]
    found = {}
    positions = sorted(pairs)
    starts = [0, *(i for i in range(1, len(positions)) if positions[i] != positions[i - 1] + 1), len(positions)]
    for begin, end in itertools.pairwise(starts):       # without a gap, the sums run over whole columns
        run = positions[begin:end]
        sides = []
        for side in (0, 1):
            samples = [pairs[at][side] for at in run]
            sums = [1 << TAP_SHIFT - 1] * (len(run) - reach)
            for back, tap in TAPS:
                sums = [total + tap * value for total, value in zip(sums, samples[reach - back:], strict=False)]
            sides.append([max(-32768, min(32767, total >> TAP_SHIFT)) for total in sums])
        found.update(zip(run[reach:], zip(*sides, strict=True), strict=True))
    return found


@dataclass
class SoundPiece:
    block: int
    first: int                  # position in pairs of the whole stream
    pairs: list[tuple[int, int]]
    mono: bool


def sound_pieces(datagrams: list[bytes], result: Comparison, channel_mode: str, half: bool) -> list[SoundPiece]:
    size = sr.SOUND_PAIRS // 2 if half else sr.SOUND_PAIRS
    found = []
    numbers = unwrap([int.from_bytes(data[:2], "little") for data in datagrams])
    for number, data in zip(numbers, datagrams, strict=True):
        try:
            first, pairs, mono = sr.decode_sound(data)
        except sr.StreamFormatError as exc:
            result.note(f"block {number}: {exc}")
            continue
        if bool(data[2] & sr.SOUND_HALF_RATE) != half:
            result.note(f"block {number}: not at {24000 if half else 48000} Hz")
            continue
        if channel_mode != "auto" and mono != (channel_mode == "mono"):
            result.note(f"block {number}: {'mono' if mono else 'stereo'} in a {channel_mode} stream")
        found.append(SoundPiece(number, number * size + first, pairs, mono))
    return found


def compare_audio(wired: list[bytes], wifi: list[bytes], channel_mode: str = "auto",
                  sample_rate: int = 48000) -> Comparison:
    result = Comparison(f"{channel_mode} sound at {sample_rate} Hz")
    half = sample_rate == 24000
    step = 2 if half else 1
    size = sr.SOUND_PAIRS // step
    pieces = sound_pieces(wifi, result, channel_mode, half)
    result.received = sum(len(piece.pairs) for piece in pieces)
    result.count_lost(wifi)
    split: dict[int, set[bool]] = {}
    for piece in pieces:
        if len(piece.pairs) < size:
            split.setdefault(piece.block, set()).add(piece.first % size != 0)
    if split:
        first, last = min(p.block for p in pieces), max(p.block for p in pieces)
        for block, parts in split.items():
            # Both parts are packets. A capture can begin or end partway through a block.
            if len(parts) == 2 or first < block < last:
                result.sent += 1
                result.lost += len(parts) == 1
    reference = wired_pairs(wired)
    if half:
        reference = half_rate_at_every_pair(reference)

    def differs(got: tuple[int, int], mono: bool, expected: tuple[int, int]) -> bool:
        left, right = expected
        if not mono:
            return got != expected
        return got[0] != (left + right) >> 1 or (channel_mode == "auto" and abs(left - right) > AUTO_TOLERANCE)

    def matching(offset: int, piece: SoundPiece, at: int) -> int:
        count = 0
        for i in range(at, min(at + ANCHOR_PAIRS, len(piece.pairs))):
            expected = reference.get((piece.first + i) * step + offset)
            count += expected is not None and not differs(piece.pairs[i], piece.mono, expected)
        return count

    # Where in the wired stream the Wi-Fi stream is: look for a few stretches with enough different values.
    exact: dict = {}
    means: dict = {}
    for position, (left, right) in reference.items():
        exact.setdefault((left, right), []).append(position)
        means.setdefault((left + right) >> 1, []).append(position)
    anchors = []
    for piece in pieces:
        skip = FILTER_START if half and piece.block == pieces[0].block else 0
        if len(set(piece.pairs[skip:skip + ANCHOR_PAIRS])) >= ANCHOR_VALUES:
            anchors.append((piece, skip))
    anchors = anchors[::max(1, len(anchors) // ANCHORS)]
    if not anchors:
        if result.received:
            result.note("the sound has no stretch with enough different values to be found in the wired stream")
        return result
    scores: Counter = Counter()
    for piece, skip in anchors:
        candidates = set()
        for i in range(skip, skip + ANCHOR_VALUES):
            if i >= len(piece.pairs):
                break
            table, key = (means, piece.pairs[i][0]) if piece.mono else (exact, piece.pairs[i])
            candidates.update(position - (piece.first + i) * step for position in table.get(key, ()))
        for offset in candidates:
            count = matching(offset, piece, skip)
            if count >= ANCHOR_VALUES:
                scores[offset] += count
    if not scores:
        result.note("the Wi-Fi sound is nowhere in the wired stream")
        return result
    result.offset = max(scores, key=lambda offset: (scores[offset], -abs(offset)))

    for piece in pieces:
        for i, got in enumerate(piece.pairs):
            if half and piece.block == pieces[0].block and piece.first + i - pieces[0].first < FILTER_START:
                continue
            expected = reference.get((piece.first + i) * step + result.offset)
            if expected is None:
                continue
            result.compared += 1
            if not differs(got, piece.mono, expected):
                continue
            pair = piece.first + i - piece.block * size
            channel = "mono" if piece.mono else "left" if got[0] != expected[0] else "right"
            result.note(f"block {piece.block & 0xFFFF} pair {pair} {channel}: {got}, wired {expected}")
    return result
