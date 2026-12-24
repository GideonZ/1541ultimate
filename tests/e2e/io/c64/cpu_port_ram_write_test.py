#!/usr/bin/env python3
"""E2E: a CPU write to $00 or $01 stores the VIC-II's byte in the RAM underneath.

The 6510 keeps $00 and $01 for its own port. On a write there it does not drive
the data bus, but the RAM is still written, with the byte the VIC-II fetched in
the first half of that cycle. The CPU can never read that RAM cell back; the
VIC-II and a DMA read can. Emu-Fuxx0r V2.0 (#1098) reads the cells through a
sprite and refuses to run when they hold anything else. #1168 has the bus-level
description, and VICE's testprogs/general/ram0001 tests the same behaviour.

`cpu_port_ram_write.asm` makes every byte the VIC-II can fetch the same marker,
so the expected value does not depend on when in the frame the write lands.
For each marker, the suite:

- writes two other bytes to $0000 and $0001 by DMA, and reads them back, which
  shows that readmem reads the RAM cells and not the CPU port;
- has the program write $2F to $00 and $37 to $01;
- expects the marker in both cells.

A cell that still holds its own byte was not written. The marker differs from
the values the CPU writes and from the operands of the two instructions, so a
core that stores a CPU byte fails as well. Several markers rule out a constant.

The last check is that the CPU still reads its port at $00 and $01.

The suite does not check which cycle the byte was fetched in.

The machine whose core is tested is the one with the 6510: for a cartridge
target, the computer it is plugged into. Turbo is switched off for the run where
the machine has it, because above 1 MHz not every CPU cycle has a VIC-II fetch
in front of it. The setting is put back afterwards.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                            # noqa: E402
import machine as machine_lib                         # noqa: E402
import targets                                        # noqa: E402
from api import UltimateApi, identify_machine         # noqa: E402
from assembler import assemble                        # noqa: E402
from report import (Failure, check, detail,           # noqa: E402
                    format_exception, suite_fail, suite_ok, suite_skip, teardown_step)
from wait import wait_until                           # noqa: E402

SUITE = "cpu_port_ram_write_test"

PROGRAM = Path(__file__).resolve().parent / "cpu_port_ram_write.asm"

CELLS = 0x0000          # the RAM under the 6510's port, two bytes

# The mailbox of cpu_port_ram_write.asm; these mirror its equates.
REQUEST = 0xC000
MARKER = 0xC001
DONE = 0xC002
CPU_READS = 0xC003      # what the CPU read from $00 and $01, two bytes
NOT_STARTED = 0xFF      # in DONE until the program clears it

DDR_VALUE = 0x2F
PORT_VALUE = 0x37
PORT_BANKING = 0x07     # the other lines of $01 belong to the cassette port

# The marker, and what $0000 and $0001 hold before the write. None of them is a
# value or an operand of the two store instructions.
ROUNDS = ((0xC3, b"\xA5\x5A"), (0x3C, b"\x5A\xA5"),
          (0x96, b"\xC3\x3C"), (0x69, b"\x3C\xC3"))

TURBO_STORE = "U64 Specific Settings"
TURBO_ITEM = "Turbo Control"
TURBO_OFF = "Off"

START_TIMEOUT_SECONDS = 10.0
ROUND_TIMEOUT_SECONDS = 2.0


def cells(data: bytes) -> str:
    return " ".join(f"{byte:02X}" for byte in data)


def turbo_setting(core: UltimateApi) -> str | None:
    """The machine's Turbo Control, or None where it has no such setting."""
    if TURBO_STORE not in core.configs.category_names():
        return None
    if TURBO_ITEM not in core.configs.category(TURBO_STORE):
        return None
    return core.configs.current(TURBO_STORE, TURBO_ITEM)


def start_program(device: UltimateApi) -> None:
    device.machine.writemem(DONE, bytes([NOT_STARTED]), idempotent=True)
    code, _, body = device.runners.upload("run_prg", assemble(PROGRAM))
    if code != 200:
        raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")
    wait_until(lambda: device.machine.readmem(DONE, 1)[0] == 0,
               "the program to start", timeout=START_TIMEOUT_SECONDS)


def check_round(device: UltimateApi, number: int, marker: int, before: bytes) -> None:
    device.machine.writemem(CELLS, before, idempotent=True)
    held = device.machine.readmem(CELLS, len(before))
    if held != before:
        raise Failure(f"$0000/$0001 read back as {cells(held)} after a DMA write of "
                      f"{cells(before)}, so the RAM cells cannot be observed")

    device.machine.writemem(MARKER, bytes([marker]), idempotent=True)
    device.machine.writemem(REQUEST, bytes([number]), idempotent=True)
    wait_until(lambda: device.machine.readmem(DONE, 1)[0] == number,
               f"the program to finish round {number}", timeout=ROUND_TIMEOUT_SECONDS)

    after = device.machine.readmem(CELLS, len(before))
    detail(f"$0000/$0001: {cells(before)} before the CPU's writes, {cells(after)} after")
    if after == before:
        raise Failure(f"$0000/$0001 still hold {cells(before)}: the CPU's writes to "
                      f"$00/$01 did not change the RAM")
    if after != bytes([marker, marker]):
        raise Failure(f"$0000/$0001 hold {cells(after)}, not the VIC-II's byte "
                      f"{marker:02X} in both")


def check_port(device: UltimateApi) -> None:
    ddr, port = device.machine.readmem(CPU_READS, 2)
    detail(f"the CPU reads $00 = ${ddr:02X}, $01 = ${port:02X}")
    if ddr != DDR_VALUE or port & PORT_BANKING != PORT_VALUE & PORT_BANKING:
        raise Failure(f"the CPU reads ${ddr:02X} ${port:02X} from $00/$01 after writing "
                      f"${DDR_VALUE:02X} ${PORT_VALUE:02X}")


def run(args) -> str | None:
    """Run the suite, or answer why this machine cannot run it."""
    password = args.password or None
    device = UltimateApi(args.host, password, args.timeout)
    computer = targets.resolve(args.host).input_host
    core = UltimateApi(computer, password, args.timeout)
    tested = identify_machine(computer, password, args.timeout)

    label = "a CPU write to $00/$01 stores the VIC-II's byte in RAM"
    if tested.skip_without_fix(machine_lib.CPU_PORT_WRITE_REACHES_RAM, label):
        return tested.missing_fix(machine_lib.CPU_PORT_WRITE_REACHES_RAM)

    turbo = turbo_setting(core)
    # Every check runs, so one failure does not hide the result of the others.
    failures = []
    try:
        with check("the stimulus runs at 1 MHz"):
            if turbo not in (None, TURBO_OFF):
                core.configs.set(TURBO_STORE, TURBO_ITEM, TURBO_OFF)
            start_program(device)
        for number, (marker, before) in enumerate(ROUNDS, start=1):
            try:
                with check(f"{label}: ${marker:02X}"):
                    check_round(device, number, marker, before)
            except Failure as exc:
                failures.append(exc)
        try:
            with check("the CPU still reads its port at $00/$01"):
                check_port(device)
        except Failure as exc:
            failures.append(exc)
        if failures:
            raise failures[0]
    finally:
        restored = True
        if turbo not in (None, "", TURBO_OFF):
            restored = teardown_step(
                "restore Turbo Control",
                lambda: core.configs.set(TURBO_STORE, TURBO_ITEM, turbo))
        stopped = teardown_step("stop the program", device.machine.reset)
        if not (restored and stopped) and sys.exc_info()[0] is None:
            raise Failure("the machine was not put back as it was found")
    return None


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check that a CPU write to $00 or $01 stores the byte the VIC-II "
                    "fetched in the RAM underneath.")
    cli.add_device_arguments(parser)
    args = parser.parse_args()
    try:
        skipped = run(args)
    except Exception as exc:            # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    if skipped:
        suite_skip(SUITE, skipped)
    else:
        suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
