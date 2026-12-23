#!/usr/bin/env python3
"""E2E: a transfer of the REU starts in the cycle, takes the cycles and leaves the registers of a 17xx.

`reu_transfer.asm` runs eight transfers of 16 bytes and for each stores how
many cycles it took from the CPU, by a timer of CIA 2, and what the REU's
registers read afterwards. Then it has the REU and the CPU read that timer.

  the cycles     A 17xx takes one cycle for each byte, two in a swap, and one
                 more where a verify fails before the last byte. Master takes
                 one more than that wherever the last access to the C64 is a
                 read: in a transfer to the REU and in a verify.
  the registers  After a verify that found a difference a 17xx has stepped past
                 the byte and has counted it. On the last byte it reports the
                 end of the block as well; on the byte before the last it does
                 so if the last one is equal. Master stops on the byte, counts
                 nothing and reports no end.
  the start      A 17xx moves its first byte in the cycle after the write of
                 the command. Master lets one cycle pass before it.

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
START = 0xC001                  # the timer as the REU read it, then as the CPU did
LENGTH = 16
BUFFER_PAGE = 0xC1

# Status: the transfer reached its end; a verify found a difference. The other
# bits are the interrupt, which is off, and the size and version of the REU.
END_OF_BLOCK = 0x40
VERIFY_ERROR = 0x20
STATUS_MASK = END_OF_BLOCK | VERIFY_ERROR
# Command of a verify once it is over: not armed, $FF00 not awaited, verify.
VERIFY_DONE = 0x13

# The CPU reads the timer four cycles after the write that stands in for the
# command, and the timer counts down.
CPU_READ_AFTER = 4
FIRST_ACCESS_AFTER = 1          # a 17xx

# name, cycles of a 17xx, and for a verify: status, bytes stepped, bytes left
TRANSFERS = (
    ("C64 to REU", LENGTH, None),
    ("REU to C64", LENGTH, None),
    ("verify, equal", LENGTH, (END_OF_BLOCK, LENGTH, 1)),
    ("verify, the last byte differs", LENGTH, (END_OF_BLOCK | VERIFY_ERROR, LENGTH, 1)),
    ("verify, byte 5 differs", 5 + 1 + 1, (VERIFY_ERROR, 5 + 1, LENGTH - 5 - 1)),
    ("verify, the byte before the last differs", LENGTH,
     (END_OF_BLOCK | VERIFY_ERROR, LENGTH - 1, 1)),
    ("verify, the last two bytes differ", LENGTH, (VERIFY_ERROR, LENGTH - 1, 1)),
    ("swap", 2 * LENGTH, None),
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


def measure(device: UltimateApi, image: bytes) -> tuple[dict[str, bytes], bytes]:
    """Start the program without the loader; its eight bytes for each transfer, and the start."""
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
    return ({name: raw[i * RESULT_BYTES:(i + 1) * RESULT_BYTES]
             for i, (name, _, _) in enumerate(TRANSFERS)},
            device.machine.readmem(START, 2))


def wrong_cycles(measured: dict[str, bytes], names) -> list[str]:
    wrong = []
    for name, cycles, _ in TRANSFERS:
        if name in names:
            detail(f"{name}: {measured[name][0]} cycles")
            if measured[name][0] != cycles:
                wrong.append(f"{name} takes {measured[name][0]} cycles, not {cycles}")
    return wrong


def wrong_registers(measured: dict[str, bytes]) -> list[str]:
    wrong = []
    for name, _, after in TRANSFERS:
        if after is None:
            continue
        status, stepped, left = after
        _, got_status, command, c64_low, c64_high, reu_low, length_low, length_high = measured[name]
        got = (got_status & STATUS_MASK, command, c64_low, c64_high, reu_low,
               length_low | length_high << 8)
        expected = (status, VERIFY_DONE, stepped, BUFFER_PAGE, stepped, left)
        detail(f"{name}: status ${got[0]:02X}, command ${got[1]:02X}, C64 address "
               f"${got[3]:02X}{got[2]:02X}, REU address low ${got[4]:02X}, length {got[5]}")
        if got != expected:
            wrong.append(f"{name} leaves status ${got[0]:02X}, command ${got[1]:02X}, C64 "
                         f"address ${got[3]:02X}{got[2]:02X}, REU address low ${got[4]:02X}, "
                         f"length {got[5]}; a 17xx leaves ${expected[0]:02X}, "
                         f"${expected[1]:02X}, ${expected[3]:02X}{expected[2]:02X}, "
                         f"${expected[4]:02X}, {expected[5]}")
    return wrong


def wrong_start(start: bytes) -> list[str]:
    by_reu, by_cpu = start
    after = CPU_READ_AFTER - ((by_reu - by_cpu) & 0xFF)
    detail(f"the REU reads the timer as ${by_reu:02X}, the CPU as ${by_cpu:02X}: "
           f"cycle {after} after the command")
    if after != FIRST_ACCESS_AFTER:
        return [f"the first byte moves in cycle {after} after the command, "
                f"not in cycle {FIRST_ACCESS_AFTER}"]
    return []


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
    others = [name for name, _, _ in TRANSFERS if name not in CONTROL]
    try:
        with check("[control] a transfer that ends on a write takes a cycle for each access"):
            device.configs.set(STORE, EXPANSION, ENABLED)
            device.configs.set(STORE, SIZE, REU_SIZE)
            reboot_to_basic(device)
            measured, start = measure(device, image)
            wrong = wrong_cycles(measured, CONTROL)
            if wrong:
                raise Failure("; ".join(wrong))
        # Each is checked, whatever the one before finds: they are three faults.
        failed = []
        for fix, label, verdict in (
                (machine_lib.REU_LAST_READ_CYCLE,
                 "a transfer that ends on a read takes no cycle more",
                 lambda: wrong_cycles(measured, others)),
                (machine_lib.REU_VERIFY_ERROR_REGISTERS,
                 "a verify leaves the registers of a 17xx",
                 lambda: wrong_registers(measured)),
                (machine_lib.REU_START_CYCLE,
                 "the first byte moves in the cycle after the command",
                 lambda: wrong_start(start))):
            if tested.skip_without_fix(fix, label):
                continue
            try:
                with check(f"[wrong on master] {label}"):
                    wrong = verdict()
                    if wrong:
                        raise Failure("; ".join(wrong))
            except Failure as failure:
                failed.append(failure)
        if failed:
            raise failed[0]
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
        description="Check that a transfer of the REU starts in the cycle, takes the "
                    "cycles and leaves the registers of a 17xx.")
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
