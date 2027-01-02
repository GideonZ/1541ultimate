"""Decoding of `GET /v1/machine:screenshot`.

The PNG answer is 4 bits per pixel with a 16 entry palette, the active one of the
VIC, and a pixel order of high nibble first as PNG defines it. The raw answer
(`?format=raw`) is the grab buffer: 192 bytes per line, left pixel in the low
nibble, top line first. Both cover 384 x 272 on PAL and 384 x 240 on NTSC.
"""

from __future__ import annotations

import struct
import zlib
from dataclasses import dataclass

from report import Failure
from stream_receiver import BYTES_PER_LINE, HEIGHTS, PIXELS_PER_LINE, unpack_indices

PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
PNG_COLOURS = 16
PNG_HEADER = struct.Struct(">IIBBBBB")


@dataclass(frozen=True)
class Bitmap:
    width: int
    height: int
    palette: tuple[tuple[int, int, int], ...]  # (r, g, b) per colour index
    indices: bytes  # one colour index per byte, top line first


def png_chunks(data: bytes) -> dict[bytes, bytes]:
    """The content of each chunk type, or Failure when the chunk structure or a CRC is wrong."""
    if not data.startswith(PNG_SIGNATURE):
        raise Failure(f"screenshot starts with {data[:8]!r}, not the PNG signature")
    chunks: dict[bytes, bytes] = {}
    at = len(PNG_SIGNATURE)
    while b"IEND" not in chunks:
        if len(data) < at + 12:
            raise Failure(f"PNG ends at byte {len(data)} without an IEND chunk")
        length = int.from_bytes(data[at:at + 4], "big")
        name, end = data[at + 4:at + 8], at + 8 + length
        if len(data) < end + 4 or zlib.crc32(data[at + 4:end]) != int.from_bytes(data[end:end + 4], "big"):
            raise Failure(f"PNG chunk {name!r} at byte {at} is cut short or has a wrong CRC")
        chunks[name] = chunks.get(name, b"") + data[at + 8:end]
        at = end + 4
    if at != len(data):
        raise Failure(f"{len(data) - at} bytes after the end of the PNG")
    return chunks


def parse_png(data: bytes) -> Bitmap:
    """A 4 bit palette PNG without line filters, as the screenshot handler writes it, or Failure."""
    chunks = png_chunks(data)
    if len(chunks.get(b"IHDR", b"")) != PNG_HEADER.size:
        raise Failure("PNG has no valid IHDR chunk")
    width, height, *kind = PNG_HEADER.unpack(chunks[b"IHDR"])
    if kind != [4, 3, 0, 0, 0]:
        raise Failure(f"PNG depth, colour type, compression, filter, interlace are {kind}, "
                      "expected 4 bits with a palette")
    if width != PIXELS_PER_LINE or height not in HEIGHTS:
        raise Failure(f"PNG is {width} x {height}, expected {PIXELS_PER_LINE} x one of {HEIGHTS}")
    table = chunks.get(b"PLTE", b"")
    if len(table) != 3 * PNG_COLOURS:
        raise Failure(f"PNG palette has {len(table)} bytes, expected {3 * PNG_COLOURS}")
    try:
        pixels = zlib.decompress(chunks.get(b"IDAT", b""))
    except zlib.error as exc:
        raise Failure(f"PNG pixel data cannot be decompressed: {exc}") from exc
    stride = 1 + BYTES_PER_LINE
    if len(pixels) != stride * height or any(pixels[::stride]):
        raise Failure(f"PNG pixel data have {len(pixels)} bytes or use line filters")
    swapped = b"".join(bytes(((value & 0x0F) << 4) | (value >> 4) for value in pixels[at + 1:at + stride])
                       for at in range(0, len(pixels), stride))
    palette = tuple((table[i], table[i + 1], table[i + 2]) for i in range(0, len(table), 3))
    return Bitmap(width, height, palette, unpack_indices(swapped))


def parse_raw(data: bytes) -> tuple[int, bytes]:
    """`(height, indices)` of a raw screenshot, or Failure."""
    if len(data) % BYTES_PER_LINE or len(data) // BYTES_PER_LINE not in HEIGHTS:
        raise Failure(f"raw screenshot is {len(data)} bytes, expected {BYTES_PER_LINE} per line "
                      f"for one of {HEIGHTS} lines")
    return len(data) // BYTES_PER_LINE, unpack_indices(data)


def single_colour(indices: bytes) -> int | None:
    """The colour index when every pixel has it, else None."""
    return indices[0] if indices and indices.count(indices[0]) == len(indices) else None
