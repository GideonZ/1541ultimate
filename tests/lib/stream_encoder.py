"""Encoders of the two Wi-Fi stream formats, for tests that need packets without a device.

Both follow doc/stream_formats.md and share no code with the decoders in `stream_receiver.py`.
The fixed test vectors in `stream_vectors.txt` hold their results for the sources at the end of this file.
Plain Python: a picture takes about half a second.
"""

from __future__ import annotations

import random
import struct

AUTO_TOLERANCE = 16     # the largest difference of left and right that the firmware lets `auto` send as mono

PIXELS = 384
CODED_LINES = 272
PICTURE_PAYLOAD = 1440
SOUND_PAIRS = 384              # per block at 48 kHz, half of it at 24 kHz
SOUND_FULL = 1424              # a packet with this many complete bytes ends after an even number of pairs
ENCODING_CONTEXT = 2


# ------------------------------------------------------------------- pictures --


def _rotate(value: int, by: int) -> int:
    return (value << by | value >> (12 - by)) & 4095


def _start(percent: int, above: int, left: int, node: int, bit_index: int) -> int:
    if percent != 256:
        return percent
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


def _adapt(percent: int, bit: int) -> int:
    if bit:
        return min(511, percent + max(1, (511 - percent) >> 3))
    return max(1, percent - max(1, percent >> 3))


class _Arithmetic:
    def __init__(self) -> None:
        self.low = 0
        self.range = 0xFFFFFF
        self.cache = -1
        self.pending = 0
        self.out = bytearray()

    def shift(self) -> None:
        if self.low < 0xFF0000 or self.low >= 1 << 24:
            carry = self.low >> 24
            if self.cache >= 0:
                self.out.append(self.cache + carry & 255)
            while self.pending:
                self.out.append(255 + carry & 255)
                self.pending -= 1
            self.cache = self.low >> 16 & 255
        else:
            self.pending += 1
        self.low = (self.low & 0xFFFF) << 8

    def put(self, percent: int, bit: int) -> None:
        bound = (self.range >> 9) * percent
        if bit:
            self.range = bound
        else:
            self.low += bound
            self.range -= bound
        while self.range < 1 << 16:
            self.shift()
            self.range <<= 8


def encode_picture(indices: bytes) -> bytes:
    """The code of a picture of 384 colour numbers a line. Lines below the given ones have colour 0."""
    pixels = bytes(indices) + bytes(PIXELS * CODED_LINES - len(indices))
    first = [256] * 4096
    second = [256] * 4096
    coder = _Arithmetic()
    above = bytes(PIXELS + 2)
    for y in range(CODED_LINES):
        line = b"\0" + pixels[y * PIXELS:(y + 1) * PIXELS] + b"\0"
        left = 0
        for x in range(1, PIXELS + 1):
            value = line[x]
            n = above[x]
            a = left | n << 4 | above[x - 1] << 8
            b = left | n << 4 | above[x + 1] << 8
            a ^= _rotate(a, 1) ^ _rotate(a, 9)
            b ^= _rotate(b, 3) ^ _rotate(b, 11)
            node = 1
            for bit_index in (3, 2, 1, 0):
                bit = value >> bit_index & 1
                p = _start(first[a ^ node], n, left, node, bit_index)
                q = _start(second[b ^ node], n, left, node, bit_index)
                coder.put((p + q) >> 1, bit)
                first[a ^ node] = _adapt(p, bit)
                second[b ^ node] = _adapt(q, bit)
                node = node << 1 | bit
            left = value
        above = line
    for _ in range(4):
        coder.shift()
    return bytes(coder.out)


def picture_packets(code: bytes, frame: int, number: int = 0, height: int = CODED_LINES) -> list[bytes]:
    """The datagrams of one picture, numbered from `number`."""
    pieces = [code[at:at + PICTURE_PAYLOAD] for at in range(0, len(code), PICTURE_PAYLOAD)]
    packets = []
    for index, piece in enumerate(pieces):
        last = index == len(pieces) - 1
        packets.append(struct.pack("<HHHHBBH", (number + index) & 0xFFFF, frame & 0xFFFF,
                                   index | (0x8000 if last else 0), PIXELS, height // 2, 4,
                                   ENCODING_CONTEXT) + piece)
    return packets


# ---------------------------------------------------------------------- sound --


FILTER = ((0, 7), (2, -20), (4, 44), (6, -95), (8, 320), (9, 512), (10, 320), (12, -95), (14, 44),
          (16, -20), (18, 7))


def half_rate(pairs) -> list[tuple[int, int]]:
    """The filter of 24 kHz. Pair n of the result has pair 2n + 1 of `pairs` as its newest input; before them: 0."""
    out = []
    for n in range(1, len(pairs), 2):
        pair = []
        for side in (0, 1):
            value = (512 + sum(tap * pairs[n - back][side] for back, tap in FILTER if n >= back)) >> 10
            pair.append(max(-32768, min(32767, value)))
        out.append(tuple(pair))
    return out


class _Bits:
    def __init__(self) -> None:
        self.out = bytearray()
        self.held = 0
        self.count = 0

    def put(self, value: int, count: int) -> None:    # the lowest bit first
        self.held |= value << self.count
        self.count += count
        while self.count >= 8:
            self.out.append(self.held & 255)
            self.held >>= 8
            self.count -= 8

    def end(self) -> bytes:
        if self.count:
            self.out.append(self.held & 255)
        return bytes(self.out)


def encode_block(chunk, channel_mode: str = "auto", tolerance: int = AUTO_TOLERANCE, block: int = 0, half: bool = False,
                 straight=(0, 0)) -> tuple[list[bytes], list[int]]:
    """The packets of one block of pairs at the rate that is sent, and the prediction of the next block."""
    packets = []
    size = SOUND_PAIRS // 2 if half else SOUND_PAIRS
    mono = channel_mode == "mono" or (channel_mode == "auto"
                                      and all(abs(r - left) <= tolerance for left, r in chunk))
    flags = straight[0] | (0 if mono else straight[1] << 1) | (4 if mono else 0) | (8 if half else 0)
    gain = [0, 0]
    bits = None
    for n, (left, right) in enumerate(chunk):
        if bits is None:
            bits = _Bits()
            bits.put(block & 0xFFFF, 16)
            bits.put(flags, 8)
            bits.put(n // 2, 8)
            index = 0
            before, difference, mean = [0, 0], [0, 0], [1024, 1024]
        values = ((left + right) >> 1,) if mono else (left, right - left)
        for channel, value in enumerate(values):
            d = value - before[channel]
            second = d - difference[channel] if index >= 2 else d
            before[channel], difference[channel] = value, d
            if index >= 2:
                gain[channel] += (d if d >= 0 else ~d) - (second if second >= 0 else ~second)
            error = second if straight[channel] else d
            u = 2 * error if error >= 0 else -2 * error - 1
            k = (mean[channel] >> 4).bit_length()
            q = u >> k
            if q >= 8:
                bits.put(255, 8)
                bits.put(u, 20)
            else:
                bits.put((1 << q) - 1, q + 1)
                bits.put(u & ((1 << k) - 1), k)
            mean[channel] += u - (mean[channel] >> 3)
        index += 1
        if n + 1 == size or (n & 1 and len(bits.out) >= SOUND_FULL):
            packet = bits.end()
            packets.append(packet + bytes(len(packet) == 770))     # 770 bytes are Ethernet sound
            bits = None
    return packets, [int(gain[0] > 0), 0 if mono else int(gain[1] > 0)]


def encode_sound(pairs, channel_mode: str = "auto", tolerance: int = AUTO_TOLERANCE, block: int = 0,
                 half: bool = False) -> list[bytes]:
    """The packets of the whole blocks in `pairs`, which are at 48 kHz; with `half` they are filtered first."""
    if half:
        pairs = half_rate(pairs)
    size = SOUND_PAIRS // 2 if half else SOUND_PAIRS
    packets = []
    straight = [0, 0]
    for at in range(0, len(pairs) - size + 1, size):
        sent, straight = encode_block(pairs[at:at + size], channel_mode, tolerance, block, half, straight)
        packets += sent
        block += 1
    return packets


# ------------------------------------------------------- sources of the vectors --


def _pattern(colour_of, lines: int = CODED_LINES) -> bytes:
    return bytes(colour_of(x, y) for y in range(lines) for x in range(PIXELS))


def picture_dot() -> bytes:
    """Black with one block of 8 x 8 pixels of colour 1."""
    return _pattern(lambda x, y: 1 if 16 <= x < 24 and 8 <= y < 16 else 0)


def picture_bars() -> bytes:
    """A border of colour 14 around 40 columns of 8 pixels, colours 0 to 15."""
    return _pattern(lambda x, y: ((x - 32) // 8 & 15) if 32 <= x < 352 and 36 <= y < 236 else 14)


def picture_letters() -> bytes:
    """A text screen of made-up glyphs, light blue on blue."""
    glyphs = [bytes((code * 37 + row * row * 11 + row * 5) & 0x7E for row in range(8)) for code in range(27)]

    def colour(x, y):
        if not (32 <= x < 352 and 36 <= y < 236):
            return 14
        column, row = (x - 32) // 8, (y - 36) // 8
        if row > 9 or (column + row) % 7 == 0:
            return 6
        return 14 if glyphs[(column * 3 + row * 5) % 27][(y - 36) & 7] >> (7 - ((x - 32) & 7)) & 1 else 6

    return _pattern(colour)


PICTURES = {"dot": picture_dot, "bars": picture_bars, "letters": picture_letters}


def _triangle(n: int, period: int, height: int) -> int:
    return height - abs((n % period) * 4 * height // period - 2 * height)


def sound_stereo() -> list[tuple[int, int]]:
    """Two blocks of two triangle waves, a different one on each side."""
    return [(_triangle(n, 109, 9000), _triangle(n, 67, 5000)) for n in range(2 * SOUND_PAIRS)]


def sound_mono() -> list[tuple[int, int]]:
    """Two blocks with sides that differ by up to 4."""
    return [(_triangle(n, 109, 9000), _triangle(n, 109, 9000) + n % 5) for n in range(2 * SOUND_PAIRS)]


def sound_divided() -> list[tuple[int, int]]:
    """One block of noise at full level, too long for one packet."""
    rng = random.Random(1)
    return [(rng.randint(-32767, 32767), rng.randint(-32767, 32767)) for _ in range(SOUND_PAIRS)]


def sound_exact() -> list[tuple[int, int]]:
    """One block of noise whose first packet has exactly 1,424 bytes, the least at which it ends."""
    rng = random.Random(60)
    return [(rng.randint(-32767, 32767), rng.randint(-32767, 32767)) for _ in range(SOUND_PAIRS)]


def sound_reserved() -> list[tuple[int, int]]:
    """One block of noise that takes 770 bytes, so its packet has 771."""
    rng = random.Random(599)
    return [(rng.randint(-52, 52), rng.randint(-52, 52)) for _ in range(SOUND_PAIRS)]


def sound_ramp() -> list[tuple[int, int]]:
    """One block of 48 kHz pairs: both sides fall from 100 to 0 in steps of 5, then silence."""
    return [(max(0, 100 - 5 * (n // 2)),) * 2 for n in range(SOUND_PAIRS)]


# name: (source, channel mode, 24 kHz)
SOUNDS = {"stereo": (sound_stereo, "auto", False), "mono": (sound_mono, "auto", False),
          "divided": (sound_divided, "stereo", False), "exact": (sound_exact, "stereo", False),
          "reserved": (sound_reserved, "stereo", False),
          "half": (sound_stereo, "stereo", True), "ramp": (sound_ramp, "auto", False)}
