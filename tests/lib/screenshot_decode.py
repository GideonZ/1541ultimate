"""Decoding of `GET /v1/machine:screenshot`.

The BMP answer is 4 bits per pixel with a 16 entry colour table, the active
palette, and a pixel order of high nibble first as BMP defines it. The raw answer
(`?format=raw`) is the grab buffer: 192 bytes per line, left pixel in the low
nibble, top line first. Both cover 384 x 272 on PAL and 384 x 240 on NTSC.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass

from report import Failure
from stream_receiver import BYTES_PER_LINE, HEIGHTS, PIXELS_PER_LINE, unpack_indices

BMP_FILE_HEADER = 14
BMP_INFO_HEADER = 40
BMP_COLOURS = 16
BMP_TABLE_BYTES = BMP_COLOURS * 4


@dataclass(frozen=True)
class Bitmap:
    width: int
    height: int
    palette: tuple[tuple[int, int, int], ...]  # (r, g, b) per colour index
    indices: bytes  # one colour index per byte, top line first


def parse_bmp(data: bytes) -> Bitmap:
    """A 4 bit BMP as the screenshot handler writes it, or Failure."""
    if len(data) < BMP_FILE_HEADER + BMP_INFO_HEADER:
        raise Failure(f"screenshot is {len(data)} bytes, shorter than a BMP header")
    if data[:2] != b"BM":
        raise Failure(f"screenshot starts with {data[:2]!r}, not 'BM'")
    size, _, _, offset = struct.unpack_from("<IHHI", data, 2)
    if size != len(data):
        raise Failure(f"BMP header says {size} bytes, the answer has {len(data)}")
    info = struct.unpack_from("<IiiHHIIiiII", data, BMP_FILE_HEADER)
    header_size, width, height, planes, bits, compression, _, _, _, used, _ = info
    if header_size < BMP_INFO_HEADER or planes != 1 or bits != 4 or compression != 0:
        raise Failure(f"BMP is {bits} bits, compression {compression}, planes {planes}, "
                      f"header {header_size}: expected 4 bits, uncompressed, one plane")
    if width != PIXELS_PER_LINE or abs(height) not in HEIGHTS:
        raise Failure(f"BMP is {width} x {abs(height)}, expected {PIXELS_PER_LINE} x one of "
                      f"{HEIGHTS}")
    if used not in (0, BMP_COLOURS):
        raise Failure(f"BMP colour table holds {used} entries, expected {BMP_COLOURS}")
    table_at = BMP_FILE_HEADER + header_size
    if offset < table_at + BMP_TABLE_BYTES:
        raise Failure(f"BMP pixel data start at {offset}, inside the colour table")
    palette = tuple((data[table_at + 4 * i + 2], data[table_at + 4 * i + 1],
                     data[table_at + 4 * i]) for i in range(BMP_COLOURS))
    rows = abs(height)
    stride = ((width * 4 + 31) // 32) * 4
    if len(data) < offset + stride * rows:
        raise Failure(f"BMP pixel data hold {len(data) - offset} bytes, {stride * rows} needed")
    lines = [data[offset + stride * row:offset + stride * row + BYTES_PER_LINE]
             for row in range(rows)]
    if height > 0:  # bottom-up: the first row in the file is the bottom line
        lines.reverse()
    swapped = b"".join(bytes(((value & 0x0F) << 4) | (value >> 4) for value in line)
                       for line in lines)
    return Bitmap(width, rows, palette, unpack_indices(swapped))


def parse_raw(data: bytes) -> tuple[int, bytes]:
    """`(height, indices)` of a raw screenshot, or Failure."""
    if len(data) % BYTES_PER_LINE or len(data) // BYTES_PER_LINE not in HEIGHTS:
        raise Failure(f"raw screenshot is {len(data)} bytes, expected {BYTES_PER_LINE} per line "
                      f"for one of {HEIGHTS} lines")
    return len(data) // BYTES_PER_LINE, unpack_indices(data)


def single_colour(indices: bytes) -> int | None:
    """The colour index when every pixel has it, else None."""
    return indices[0] if indices and indices.count(indices[0]) == len(indices) else None
