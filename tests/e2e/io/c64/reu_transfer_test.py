#!/usr/bin/env python3
"""E2E: a transfer of the REU takes the cycles of a 17xx.

`reu_transfer.asm` runs eight transfers of 16 bytes and for each stores how
many cycles it took from the CPU, by a timer of CIA 2.

A 17xx takes one cycle for each byte, two in a swap, and one more where a
verify fails before the last byte. Master takes one more than that wherever the
last access to the C64 is a read: in a transfer to the REU and in a verify.

A transfer from the REU and a swap end on a write and are right on master: they
are the control, checked on every machine.

The program is put into memory and started with RUN, without the loader, which
takes the REU away for a moment after it has started a program. The behaviour
is the REU's in the FPGA. Sets "RAM Expansion Unit" and "REU Size" for the run
and puts both back, and reboots the machine twice.
"""

from __future__ import annotations

import argparse
import sys
import time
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

SUITE = "reu_transfer_test"

PROGRAM = Path(__file__).resolve().parent / "reu_transfer.asm"

STORE = "C64 and Cartridge Settings"
EXPANSION = "RAM Expansion Unit"
ENABLED = "Enabled"
SIZE = "REU Size"
REU_SIZE = "512 KB"

# The mailbox of reu_transfer.asm; these mirror its equates.
DONE = 0xC000
DONE_MARK = 0xA5
RESULTS = 0xC010
RESULT_BYTES = 8
LENGTH = 16

# name and the cycles of a 17xx
TRANSFERS = (
    ("C64 to REU", LENGTH),
    ("REU to C64", LENGTH),
    ("verify, equal", LENGTH),
    ("verify, the last byte differs", LENGTH),
    ("verify, byte 5 differs", 5 + 1 + 1),
    ("verify, the byte before the last differs", LENGTH),
    ("verify, the last two bytes differ", LENGTH),
    ("swap", 2 * LENGTH),
)
# The transfers that end on a write to the C64.
CONTROL = ("REU to C64", "swap")

SCREEN = 0x0400
SCREEN_BYTES = 1000
SCREEN_SPACE = 0x20
READY = bytes([0x12, 0x05, 0x01, 0x04, 0x19, 0x2E])    # READY. in screen codes
BASIC_START = 0x0801
BASIC_END_POINTERS = 0x002D     # start of variables, of arrays, end of arrays
KEYBOARD_BUFFER = 0x0277
KEYBOARD_COUNT = 0x00C6
RUN = b"RUN\r"

READY_TIMEOUT_SECONDS = 30.0
PROGRAM_TIMEOUT_SECONDS = 15.0


def reboot_to_basic(device: UltimateApi) -> None:
    """Reboot, which is when a changed cartridge setting takes effect, and wait for BASIC."""
    # Blank first, so that the READY. found is the one after the reboot.
    device.machine.writemem(SCREEN, bytes([SCREEN_SPACE]) * SCREEN_BYTES)
    device.machine.reboot()
    time.sleep(1.0)
    wait_until(lambda: READY in device.machine.readmem(SCREEN, SCREEN_BYTES),
               "BASIC to say READY. after the reboot", timeout=READY_TIMEOUT_SECONDS)


def measure(device: UltimateApi, image: bytes) -> dict[str, bytes]:
    """Start the program without the loader and return its eight bytes for each transfer."""
    address = int.from_bytes(image[:2], "little")
    if address != BASIC_START:
        raise Failure(f"the program loads to ${address:04X}, not to the start of BASIC")
    end = (address + len(image) - 2).to_bytes(2, "little")
    device.machine.writemem(DONE, bytes([0]))
    device.machine.writemem(address, image[2:])
    device.machine.writemem(BASIC_END_POINTERS, end * 3)
    device.machine.writemem(KEYBOARD_BUFFER, RUN)
    device.machine.writemem(KEYBOARD_COUNT, bytes([len(RUN)]))
    wait_until(lambda: device.machine.readmem(DONE, 1)[0] == DONE_MARK,
               "the program to finish", timeout=PROGRAM_TIMEOUT_SECONDS)
    raw = device.machine.readmem(RESULTS, RESULT_BYTES * len(TRANSFERS))
    return {name: raw[i * RESULT_BYTES:(i + 1) * RESULT_BYTES]
            for i, (name, _) in enumerate(TRANSFERS)}


def wrong_cycles(measured: dict[str, bytes], names) -> list[str]:
    wrong = []
    for name, cycles in TRANSFERS:
        if name in names:
            detail(f"{name}: {measured[name][0]} cycles")
            if measured[name][0] != cycles:
                wrong.append(f"{name} takes {measured[name][0]} cycles, not {cycles}")
    return wrong


def run(args) -> str | None:
    """Run the suite, or answer why this machine cannot run it."""
    password = args.password or None
    device = UltimateApi(args.host, password, args.timeout)
    tested = identify_machine(targets.resolve(args.host).input_host, password, args.timeout)

    settings = device.configs.category(STORE)
    if EXPANSION not in settings:
        return f'the machine has no "{EXPANSION}" setting'
    before = {item: settings[item] for item in (EXPANSION, SIZE)}
    image = assemble(PROGRAM)
    others = [name for name, _ in TRANSFERS if name not in CONTROL]
    try:
        with check("[control] a transfer that ends on a write takes a cycle for each access"):
            device.configs.set(STORE, EXPANSION, ENABLED)
            device.configs.set(STORE, SIZE, REU_SIZE)
            reboot_to_basic(device)
            measured = measure(device, image)
            wrong = wrong_cycles(measured, CONTROL)
            if wrong:
                raise Failure("; ".join(wrong))
        label = "a transfer that ends on a read takes no cycle more"
        if tested.skip_without_fix(machine_lib.REU_LAST_READ_CYCLE, label):
            return None
        with check(f"[wrong on master] {label}"):
            wrong = wrong_cycles(measured, others)
            if wrong:
                raise Failure("; ".join(wrong))
    finally:
        restored = teardown_step(
            "restore the RAM expansion settings",
            lambda: [device.configs.set(STORE, item, value) for item, value in before.items()])
        rebooted = teardown_step("reboot with them", lambda: reboot_to_basic(device))
        if not (restored and rebooted) and sys.exc_info()[0] is None:
            raise Failure("the machine was not put back as it was found")
    return None


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check that a transfer of the REU takes the cycles of a 17xx.")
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
