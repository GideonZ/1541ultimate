#!/usr/bin/env python3
"""E2E: the SID player plays the headers of every SID file version, up to the V5 features.

`FileTypeSID` reads the SID header and hands it to the SID player cartridge. HVSC's
SID_file_format.txt (V1-V5, 2026-10-09) describes the format. Each case is a synthetic
PSID with the init and play routine of sid_top_of_memory.asm at $1000, which records $01
and counts the play calls, inside an image of seeded random bytes:

- The load address in the header instead of in front of the data. The player takes the
  high byte of the load address from header byte +7D, which is then the second byte of
  the C64 data, so the firmware has to put the load address there for the player. The
  image is $0800-$C7FF and its second byte is $C0: read as the load address, the player
  would put itself at $0800, over the start of the tune. Its place is $0400.
- A v1 header whose data starts at +7C. The 6 bytes after its strings are no header
  fields: here they would say MUS data, NTSC and a free page range in the tune.
- A v5 header: name, author and released as strings of variable length (a name of 40
  characters, of which the player shows 32).
- The v5 song length table at the end of the file: it is no C64 data, and the player
  shows the length of the song, rounded to seconds.
- A v5 tune with three SIDs: the player lists the three addresses.
- A v5 tune that also needs an FM OPL chip plays.
- Invalid v5 multi-SID configurations are refused: a reserved configuration, and a SID
  in the range of the FM OPL chip.

For each tune that plays, the suite checks that the device accepts it, that the play
routine is being called, that every RAM byte of the image reads back as it was loaded,
and that the player's info screen sits outside the image and shows what it should.

Runs on every target. An Ultimate 64 maps the SIDs and the FM OPL chip of each tune
itself; the other machines play it on the SIDs they are configured with. That is enough
here, since the checks read the play calls and the info screen rather than the sound.
"""

from __future__ import annotations

import argparse
import json
import random
import struct
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                            # noqa: E402
from api import UltimateApi                           # noqa: E402
from assembler import assemble                        # noqa: E402
from report import (Failure, check, detail,           # noqa: E402
                    format_exception, suite_fail, suite_ok, teardown_step)
from sid_top_of_memory_test import (                  # noqa: E402
    MIN_CALLS_PER_WINDOW, PROGRAM, RANGE_GAP_BYTES, SCREEN_BYTES, VISIBLE_RAM,
    play_calls, screen_address, screen_text)

SUITE = "sid_header_test"

CODE_ADDRESS = 0x1000   # init, play and the call counter of sid_top_of_memory.asm
INIT_ADDRESS = 0x1000
PLAY_ADDRESS = 0x1040
CODE_END = 0x1100

FLAG_FM_OPL = 0x0800
FLAG_SONG_LENGTHS = 0x0400
FLAG_8580 = 0x0020


def refusal(response: bytes) -> str:
    """The reason the device gives for refusing a tune."""
    try:
        return "; ".join(json.loads(response).get("errors", []))
    except ValueError:
        return response[:80].decode(errors="replace")


def body(load: int, last: int, seed: int) -> bytearray:
    """Seeded random bytes from `load` to `last`, with the play routine at $1000."""
    code = assemble(PROGRAM)[2:]
    data = bytearray(random.Random(seed).randbytes(last + 1 - load))
    data[CODE_ADDRESS - load:CODE_ADDRESS - load + len(code)] = code
    return data


def psid(version: int, data: bytes, *, load: int, load_in_header: bool = False,
         title: str = "SID HEADER", author: str = "E2E", released: str = "2026",
         flags: int = 0, multi_sid: int = 0, songs: int = 1,
         data_offset: int | None = None, after_strings: bytes = b"",
         metadata: bytes | None = None, tail: bytes = b"") -> bytes:
    """A PSID file of the given version; v1 has no fields after the strings."""
    size = 0x76 if version == 1 else 0x7C
    header = bytearray(size)
    header[:4] = b"PSID"
    offset = data_offset if data_offset is not None else size + len(after_strings)
    struct.pack_into(">7H", header, 4, version, offset, load if load_in_header else 0,
                     INIT_ADDRESS, PLAY_ADDRESS, songs, 1)
    if metadata is not None:
        header[0x16:0x76] = metadata
    else:
        for at, text in ((0x16, title), (0x36, author), (0x56, released)):
            header[at:at + 0x20] = text.encode().ljust(0x20, b"\0")
    if version > 1:
        struct.pack_into(">H", header, 0x76, flags)
        header[0x7A] = multi_sid
    prefix = b"" if load_in_header else load.to_bytes(2, "little")
    return bytes(header) + after_strings + prefix + bytes(data) + tail


def v5_metadata(name: str, author: str, released: str) -> bytes:
    """Name, author and released as the spec recommends a writer to place them in the
    96 bytes at +16, for a name longer than 32 characters that shares the first 64 bytes
    with the author (the second case of its WRITER RECOMMENDATIONS)."""
    n, a = len(name), len(author)
    area = bytearray(96)
    area[:n] = name.encode()
    at = n + 1 + (64 - n - a - 2) // 2
    area[at:at + a] = author.encode()
    area[0x40:0x40 + len(released)] = released.encode()
    return bytes(area)


def damaged_ranges(device: UltimateApi, load: int, data: bytes) -> list[tuple[int, int]]:
    """The visible RAM ranges of the image that no longer hold what was loaded; the
    play routine's own page changes as it counts."""
    last = load + len(data) - 1
    damaged: list[tuple[int, int]] = []
    for low, high in VISIBLE_RAM:
        low, high = max(low, load), min(high, last + 1)
        if low >= high:
            continue
        memory = device.machine.readmem(low, high - low)
        for offset, got in enumerate(memory):
            address = low + offset
            if CODE_ADDRESS <= address < CODE_END or got == data[address - load]:
                continue
            if damaged and address - damaged[-1][1] <= RANGE_GAP_BYTES:
                damaged[-1] = (damaged[-1][0], address)
            else:
                damaged.append((address, address))
    return damaged


def play(device: UltimateApi, tune: bytes, load: int, data: bytes,
         shows: tuple[str, ...] = ()) -> str:
    """Plays `tune` and checks that it plays, stays intact and shows `shows`; returns
    the text of the info screen."""
    code, _, response = device.runners.upload("sidplay", tune)
    if code != 200:
        raise Failure(f"the device refused the tune with HTTP {code}: {refusal(response)}")

    problems = []
    try:
        per_window = play_calls(device)
        detail(f"play called {per_window} times in a second")
        if per_window < MIN_CALLS_PER_WINDOW:
            problems.append(f"play was called {per_window} times in a second, "
                            f"under {MIN_CALLS_PER_WINDOW}")
    except Failure as exc:
        problems.append(str(exc))

    damaged = damaged_ranges(device, load, data)
    if damaged:
        shown = ", ".join(f"${a:04X}-${b:04X}" for a, b in damaged[:6])
        problems.append(f"the image changed after loading at {shown}")

    last = load + len(data) - 1
    screen = screen_address(device)
    text = screen_text(device.machine.readmem(screen, SCREEN_BYTES))
    detail(f"info screen at ${screen:04X}")
    if screen + SCREEN_BYTES - 1 >= load and screen <= last:
        problems.append(f"the info screen at ${screen:04X} lies inside the image "
                        f"${load:04X}-${last:04X}")
    for expected in shows:
        if expected not in text:
            problems.append(f"the info screen does not show {expected!r}")
    if problems:
        raise Failure("; ".join(problems))
    return text


def check_load_address_in_header(device: UltimateApi) -> None:
    # ends below $8000, which puts the screen at $8C00: a tune from $0800 that ends higher has
    # its screen at $FC00, in the RAM under the KERNAL ROM that readmem can't see
    load, last = 0x0800, 0x7FFF
    data = body(load, last, 1)
    data[1] = 0xC0  # what the player would take as the high byte of the load address
    title = "LOAD ADDRESS IN THE HEADER"
    play(device, psid(2, data, load=load, load_in_header=True, title=title), load, data, (title,))


def check_v1_data_offset_7c(device: UltimateApi) -> None:
    load, last = 0x1000, 0x1FFF
    data = body(load, last, 2)
    # MUS data, NTSC, a free page range at $1200-$45FF and SIDs at $D420 and $D440: no
    # fields in a v1 header, which ends at the strings
    junk = bytes((0xFF, 0xFF, 0x12, 0x34, 0x42, 0x44))
    title = "V1 DATA AT 7C"
    play(device, psid(1, data, load=load, title=title, after_strings=junk), load, data, (title,))


def check_v5_metadata(device: UltimateApi) -> None:
    load, last = 0x1000, 0x1FFF
    data = body(load, last, 3)
    name = "A V5 NAME OF FORTY CHARACTERS IN TOTAL!!"
    author = "AN AUTHOR"
    tune = psid(5, data, load=load, metadata=v5_metadata(name, author, "2026 E2E"))
    play(device, tune, load, data, (name[:32], author))


def check_v5_song_lengths(device: UltimateApi) -> None:
    load, last = 0x1000, 0x10FF
    data = body(load, last, 4)
    # 0:42.600 and 1:00.000, BCD; the player rounds the first to 0:43
    table = bytes((0x00, 0x42, 0x06, 0x00, 0x01, 0x00, 0x00, 0x00))
    tune = psid(5, data, load=load, title="V5 SONG LENGTHS", flags=FLAG_SONG_LENGTHS,
                songs=2, tail=table)
    play(device, tune, load, data, ("V5 SONG LENGTHS", "00:43"))
    after = device.machine.readmem(last + 1, len(table))
    if after != bytes(len(table)):
        raise Failure(f"the song length table was loaded after the image: {after.hex(' ')}")


def check_v5_three_sids(device: UltimateApi) -> None:
    load, last = 0x1000, 0x1FFF
    data = body(load, last, 5)
    tune = psid(5, data, load=load, title="V5 THREE SIDS", flags=FLAG_8580, multi_sid=0x03)
    play(device, tune, load, data, ("V5 THREE SIDS", "$D400", "$D420", "$D440"))


def check_v5_fm_opl(device: UltimateApi) -> None:
    load, last = 0x1000, 0x1FFF
    data = body(load, last, 6)
    tune = psid(5, data, load=load, title="V5 FM OPL", flags=FLAG_FM_OPL)
    play(device, tune, load, data, ("V5 FM OPL",))


def check_refused(device: UltimateApi, what: str, multi_sid: int, flags: int) -> None:
    data = body(0x1000, 0x10FF, 7)
    code, _, response = device.runners.upload(
        "sidplay", psid(5, data, load=0x1000, flags=flags, multi_sid=multi_sid))
    if code == 200:
        raise Failure(f"the device accepted {what}")
    detail(f"refused with HTTP {code}: {refusal(response)}")


def run(args) -> None:
    device = UltimateApi(args.host, args.password or None, args.timeout)
    checks = (
        ("a PSID with its load address in the header plays and stays intact",
         check_load_address_in_header),
        ("a v1 PSID whose data starts at +7C plays as a PSID", check_v1_data_offset_7c),
        ("a v5 PSID shows its name, author and released", check_v5_metadata),
        ("a v5 PSID with song lengths shows them and does not load the table",
         check_v5_song_lengths),
        ("a v5 PSID with three SIDs lists their addresses", check_v5_three_sids),
        ("a v5 PSID that needs an FM OPL chip plays", check_v5_fm_opl),
        ("a v5 PSID with a reserved multi-SID configuration is refused",
         lambda d: check_refused(d, "a reserved multi-SID configuration", 0x72, 0)),
        ("a v5 PSID with a SID in the FM OPL range is refused",
         lambda d: check_refused(d, "a SID at $DF00 next to the FM OPL chip", 0x36, FLAG_FM_OPL)),
    )
    # Every check runs, so one failure does not hide the result of the others.
    failures = []
    try:
        for label, fn in checks:
            try:
                with check(label):
                    fn(device)
            except Failure as exc:
                failures.append(exc)
        if failures:
            raise failures[0]
    finally:
        # A reboot removes the player's cartridge and ends the SID configuration of the
        # tune; see sid_top_of_memory_test.py.
        teardown_step("stop the tune", device.machine.reboot)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check that the SID player plays the headers of every SID file version, "
                    "up to the V5 features.")
    cli.add_device_arguments(parser)
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:            # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
