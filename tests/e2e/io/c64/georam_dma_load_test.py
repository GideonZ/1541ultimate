#!/usr/bin/env python3
"""E2E: a GeoRAM is still there for a program the device has loaded and started.

"Run" and "Load" in the menu and `runners:run_prg` put a program into memory by
DMA. For that the firmware swaps the configured cartridge for a loader of its
own, and puts the configured one back when the loader is done. The machine is
running then, so the cartridge logic takes the type over on the force bit, and
a force outside of a reset left every cartridge switched off, for a freezer to
switch on. A GeoRAM has no freezer: after a DMA load it was gone until the next
reset, and the program that was to use it found none (#400).

`georam_dma_load.asm` waits half a second, writes a byte to each of two pages
of the GeoRAM and reads both back. The wait is there because the firmware puts
the GeoRAM back only once it has seen the loader switch itself off, and the
program is running by then: on an Ultimate II+L a program that asks at once, or
40 ms after its start, still finds none, and one that asks after 170 ms does.
That gap is not what this suite is about.

  control   with the GeoRAM configured and the machine rebooted, the program is
            put into memory without the loader and started with RUN: it reads
            both bytes back.
  the load  the device loads and starts the same program: it reads both bytes
            back as well. Master reads neither.

The behaviour is the cartridge logic's in the FPGA. Sets "RAM Expansion Unit"
and "REU Size" for the run and puts both back, and reboots the machine twice.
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

SUITE = "georam_dma_load_test"

PROGRAM = Path(__file__).resolve().parent / "georam_dma_load.asm"

STORE = "C64 and Cartridge Settings"
EXPANSION = "RAM Expansion Unit"
GEORAM = "GeoRAM Mode"
# The GeoRAM takes its size from the REU's.
SIZE = "REU Size"
GEORAM_SIZE = "512 KB"

# The mailbox of georam_dma_load.asm; these mirror its equates.
DONE = 0xC000
RESULT_BYTES = 3
DONE_MARK = 0xA5
EXPECTED = bytes([0x5A, 0xC3])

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
PROGRAM_TIMEOUT_SECONDS = 10.0


def reboot_to_basic(device: UltimateApi) -> None:
    """Reboot, which is when a changed cartridge setting takes effect, and wait for BASIC."""
    # Blank first, so that the READY. found is the one after the reboot.
    device.machine.writemem(SCREEN, bytes([SCREEN_SPACE]) * SCREEN_BYTES)
    device.machine.reboot()
    time.sleep(1.0)
    wait_until(lambda: READY in device.machine.readmem(SCREEN, SCREEN_BYTES),
               "BASIC to say READY. after the reboot", timeout=READY_TIMEOUT_SECONDS)


def result(device: UltimateApi, how: str) -> bytes:
    """Wait for the program and return the two bytes it read from the GeoRAM."""
    wait_until(lambda: device.machine.readmem(DONE, 1)[0] == DONE_MARK,
               f"the program to finish, {how}", timeout=PROGRAM_TIMEOUT_SECONDS)
    read = device.machine.readmem(DONE, RESULT_BYTES)[1:]
    detail(f"{how}: page 0 reads ${read[0]:02X}, page 1 reads ${read[1]:02X}")
    return read


def start_without_loader(device: UltimateApi, image: bytes) -> None:
    address = int.from_bytes(image[:2], "little")
    if address != BASIC_START:
        raise Failure(f"the program loads to ${address:04X}, not to the start of BASIC")
    end = (address + len(image) - 2).to_bytes(2, "little")
    device.machine.writemem(DONE, bytes(RESULT_BYTES))
    device.machine.writemem(address, image[2:])
    device.machine.writemem(BASIC_END_POINTERS, end * 3)
    device.machine.writemem(KEYBOARD_BUFFER, RUN)
    device.machine.writemem(KEYBOARD_COUNT, bytes([len(RUN)]))


def start_with_loader(device: UltimateApi, image: bytes) -> None:
    device.machine.writemem(DONE, bytes(RESULT_BYTES))
    code, _, body = device.runners.upload("run_prg", image)
    if code != 200:
        raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")


def run(args) -> str | None:
    """Run the suite, or answer why this machine cannot run it."""
    password = args.password or None
    device = UltimateApi(args.host, password, args.timeout)
    tested = identify_machine(targets.resolve(args.host).input_host, password, args.timeout)

    label = "a program the device loads and starts finds the GeoRAM"
    settings = device.configs.category(STORE)
    if EXPANSION not in settings:
        return f'the machine has no "{EXPANSION}" setting'
    before = {item: settings[item] for item in (EXPANSION, SIZE)}
    image = assemble(PROGRAM)
    try:
        with check("[control] a program started without the loader finds the GeoRAM"):
            device.configs.set(STORE, EXPANSION, GEORAM)
            device.configs.set(STORE, SIZE, GEORAM_SIZE)
            reboot_to_basic(device)
            start_without_loader(device, image)
            read = result(device, "started with RUN")
            if read != EXPECTED:
                raise Failure(f"the GeoRAM answers ${read[0]:02X} ${read[1]:02X}, not "
                              f"${EXPECTED[0]:02X} ${EXPECTED[1]:02X}: it is not there at all")
        if tested.skip_without_fix(machine_lib.GEORAM_SURVIVES_DMA_LOAD, label):
            return None
        with check(f"[wrong on master] {label}"):
            start_with_loader(device, image)
            read = result(device, "loaded and started by the device")
            if read != EXPECTED:
                raise Failure(f"the GeoRAM answers ${read[0]:02X} ${read[1]:02X}, not "
                              f"${EXPECTED[0]:02X} ${EXPECTED[1]:02X}")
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
        description="Check that a GeoRAM is still there for a program the device has "
                    "loaded and started.")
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
