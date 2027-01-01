#!/usr/bin/env python3
"""E2E: an Action Replay cartridge starts, reaches its ROM banks and RAM, and lets go.

Two CRT types use the Action Replay logic (c_action in all_carts_v5.vhd): type 1,
Action Replay, with 32K of ROM and 8K of RAM, and type 36, Retro Replay, with 64K
of ROM and 32K of RAM. An Action Replay MK7 image can be either, so both run.

The suite does not ship a ROM image. It builds both CRTs here. Bank 0 autostarts
in 8K mode, which is what a reset selects, and copies action_replay_banks.asm to
RAM. That routine uses $DE00 as the freezer ROMs do: bits 7, 4 and 3 select the
bank, bit 5 puts the cartridge RAM at $8000, bits 1 and 0 drive EXROM and GAME,
and bit 2 disables the cartridge until the next reset. It checks that

- every bank is reached at $8000, at $A000 in 16K mode and, for type 1, at $DF00
- all 8K of every bank read back right, by a 16-bit sum over random contents
- the cartridge RAM keeps its contents apart from the C64 RAM under it, and the
  four RAM banks of a Retro Replay are separate once AllowBank in $DE01 is set
- EXROM and GAME high show the C64's RAM, and the ROM comes back after that
- after bit 2 is written, the cartridge ignores $DE00, and the KERNAL's reset
  routine reaches the BASIC prompt

The $DF00 results are not checked for type 36. The firmware leaves the REU and
Ultimate Audio enabled there, so what answers depends on the device's settings.

The suite does not press the freeze button and does not run a real freezer ROM,
so it does not show that a particular Action Replay image starts.
"""

from __future__ import annotations

import argparse
import random
import sys
import time
from dataclasses import dataclass
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                                      # noqa: E402
from api import READY_WINDOW, SCREEN_RAM, UltimateApi           # noqa: E402
from assembler import assemble                                  # noqa: E402
from report import (Failure, check, detail, format_exception,   # noqa: E402
                    suite_fail, suite_ok, teardown_step)

SUITE = "action_replay_cartridge_test"
SOURCE = Path(__file__).with_name("action_replay_banks.asm")

BANK_SIZE = 0x2000
MARKER = 0x1FF0             # $9FF0, $BFF0 and $DFF0 all show this byte of a bank
ROUTINE_OFFSET = 0x100
RESULTS = 0xC800            # the layout is in action_replay_banks.asm
RESULTS_SIZE = 0x40
BLANK = 0xA5                # no expected marker, so a byte never written cannot pass
RAM_MARK = 0x50             # plus the RAM bank, in cartridge RAM
C64_RAM_MARK = 0xEE         # in the C64 RAM at the same address
RUN_TIMEOUT_SECONDS = 15.0


@dataclass(frozen=True)
class Cartridge:
    name: str
    crt_type: int
    rom_banks: int
    ram_banks: int
    owns_io2: bool          # the firmware switches everything else at $DF00 off


CARTRIDGES = (
    Cartridge("Action Replay", 1, 4, 1, True),
    Cartridge("Retro Replay", 36, 8, 4, False),
)

# Bank 0 at $8000: the CBM80 autostart header, then a loop that copies one page
# from $8100 to $0800 and jumps to it.
BOOT = bytes([
    0x09, 0x80, 0x09, 0x80,             # $8000 cold and warm start vectors: $8009
    0xC3, 0xC2, 0xCD, 0x38, 0x30,       # $8004 "CBM80"
    0x78,                               # $8009 SEI
    0xA2, 0x00,                         # $800A LDX #$00
    0xBD, 0x00, 0x81,                   # $800C LDA $8100,X
    0x9D, 0x00, 0x08,                   # $800F STA $0800,X
    0xE8,                               # $8012 INX
    0xD0, 0xF7,                         # $8013 BNE $800C
    0x4C, 0x00, 0x08,                   # $8015 JMP $0800
])


def marker(bank: int) -> int:
    return 0x30 + bank


def rom_banks(cart: Cartridge) -> list[bytes]:
    """The 8K banks: random bytes, a marker each, and the program in bank 0."""
    routine = assemble(SOURCE, {
        "BANKS": cart.rom_banks, "RAM_BANKS": cart.ram_banks, "RESULTS": RESULTS,
        "RAM_MARK": RAM_MARK, "C64_RAM_MARK": C64_RAM_MARK})[2:]
    if len(routine) > 0x100:
        raise Failure(f"{SOURCE.name} is {len(routine)} bytes; bank 0 copies one page")
    banks = []
    for bank in range(cart.rom_banks):
        rom = bytearray(random.Random(bank).randbytes(BANK_SIZE))
        rom[MARKER] = marker(bank)
        rom[MARKER + 1] = 0x00          # neither RAM mark
        if bank == 0:
            rom[0:len(BOOT)] = BOOT
            rom[ROUTINE_OFFSET:ROUTINE_OFFSET + len(routine)] = routine
        banks.append(bytes(rom))
    return banks


def build_crt(cart: Cartridge, banks: list[bytes]) -> bytes:
    header = bytearray(0x40)
    header[0:16] = b"C64 CARTRIDGE   "
    header[0x10:0x14] = (0x40).to_bytes(4, "big")
    header[0x14:0x16] = b"\x01\x00"
    header[0x16:0x18] = cart.crt_type.to_bytes(2, "big")
    header[0x19] = 1                                # EXROM low, GAME high: 8K mode
    header[0x20:0x2C] = b"FREEZER-TEST"
    image = bytes(header)
    for bank, rom in enumerate(banks):
        image += b"CHIP" + (0x10 + BANK_SIZE).to_bytes(4, "big") + (0).to_bytes(2, "big")
        image += bank.to_bytes(2, "big") + (0x8000).to_bytes(2, "big")
        image += BANK_SIZE.to_bytes(2, "big") + rom
    return image


def expect(what: str, seen: bytes, wanted: bytes) -> None:
    if seen != wanted:
        detail(f"{what}: read {seen.hex(' ')}, want {wanted.hex(' ')}")
        raise Failure(f"{what} is wrong")


def check_results(cart: Cartridge, banks: list[bytes], results: bytes) -> list[Failure]:
    """Compare what the routine stored; every group is checked, so one failure hides none."""
    def row(offset: int, length: int) -> bytes:
        return results[offset:offset + length]

    markers = bytes(marker(bank) for bank in range(cart.rom_banks))
    sums = [sum(rom) & 0xFFFF for rom in banks]
    ram_marks = bytes(RAM_MARK | bank for bank in range(cart.ram_banks))

    def rom() -> None:
        expect("the marker at $9FF0 of each bank", row(0x00, cart.rom_banks), markers)
        expect("the marker at $BFF0 of each bank in 16K mode", row(0x08, cart.rom_banks), markers)
        if cart.owns_io2:
            expect("the marker at $DFF0 of each bank", row(0x10, cart.rom_banks), markers)

    def contents() -> None:
        expect("the low byte of each bank's sum", row(0x18, cart.rom_banks),
               bytes(value & 0xFF for value in sums))
        expect("the high byte of each bank's sum", row(0x20, cart.rom_banks),
               bytes(value >> 8 for value in sums))

    def ram() -> None:
        expect("the cartridge RAM at $9FF1", row(0x28, cart.ram_banks), ram_marks)
        if cart.owns_io2:
            expect("the cartridge RAM at $DFF1", row(0x30, cart.ram_banks), ram_marks)

    def release() -> None:
        expect("$9FF1 with EXROM and GAME high", row(0x38, 1), bytes([C64_RAM_MARK]))
        expect("$9FF0 with the ROM back", row(0x39, 1), markers[:1])
        expect("$9FF1 with the cartridge disabled", row(0x3A, 1), bytes([C64_RAM_MARK]))
        expect("$9FF1 after a $DE00 write to the disabled cartridge", row(0x3B, 1),
               bytes([C64_RAM_MARK]))

    failures = []
    for label, body in (
            (f"{cart.name}: $DE00 reaches all {cart.rom_banks} ROM banks", rom),
            (f"{cart.name}: every byte of the {cart.rom_banks * 8}K ROM adds up", contents),
            (f"{cart.name}: the cartridge RAM is separate from the C64's", ram),
            (f"{cart.name}: $DE00 switches the ROM off and disables the cartridge", release)):
        try:
            with check(label):
                body()
        except Failure as exc:
            failures.append(exc)
    return failures


def run_cartridge(device: UltimateApi, cart: Cartridge) -> list[Failure]:
    banks = rom_banks(cart)
    try:
        with check(f"{cart.name}: a type {cart.crt_type} CRT starts and runs from bank 0"):
            # Blank the results and the screen, so nothing left by an earlier run can pass.
            device.machine.writemem(RESULTS, bytes([BLANK]) * RESULTS_SIZE)
            device.machine.writemem(SCREEN_RAM, b"\x20" * READY_WINDOW)
            code, _, body = device.runners.upload("run_crt", build_crt(cart, banks))
            if code != 200:
                raise Failure(f"runners:run_crt returned HTTP {code}: {body[:160]!r}")
            deadline = time.monotonic() + RUN_TIMEOUT_SECONDS
            while True:
                results = device.machine.readmem(RESULTS, RESULTS_SIZE)
                if results[-1] == 0x01:
                    break
                if time.monotonic() >= deadline:
                    detail(f"results so far: {results.hex(' ')}")
                    raise Failure("the routine copied from bank 0 did not finish within "
                                  f"{RUN_TIMEOUT_SECONDS:.0f} s")
                time.sleep(0.25)
    except Failure as exc:
        return [exc]
    failures = check_results(cart, banks, results)
    try:
        with check(f"{cart.name}: the KERNAL reaches BASIC once the cartridge is disabled"):
            if not device.machine.wait_until_ready():
                raise Failure("no READY. prompt after the cartridge was disabled")
    except Failure as exc:
        failures.append(exc)
    return failures


def run(args) -> None:
    device = UltimateApi(args.host, args.password or None, args.timeout)
    failures = []
    try:
        for cart in CARTRIDGES:
            failures += run_cartridge(device, cart)
        if failures:
            raise failures[0]
    finally:
        # A reboot removes the cartridge; a reset would boot straight back into it.
        teardown_step("restore the configured cartridge", device.machine.reboot)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check that Action Replay and Retro Replay cartridges start, reach "
                    "their ROM banks and RAM, and can be disabled.")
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
