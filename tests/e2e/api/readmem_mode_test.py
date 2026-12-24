#!/usr/bin/env python3
# E2E: readmem mode=stop stops the 6510 for the copy, and the default read does not.

"""Verify the `mode` parameter of GET /v1/machine:readmem on the U64 family.

readmem_mode_e2e.asm records the longest time between two passes of a tight loop. A read that
stops the 6510 shows there as a gap of thousands of cycles; a read through the memory window
while it runs steals single cycles. The checks:

1. without mode, with mode=live and with mode=stop, the same bytes come back,
2. any other mode is refused with HTTP 400,
3. without mode and with mode=live the 6510 is never halted for HALT_CYCLES or more,
4. with mode=stop it is halted for longer than STOP_CYCLES, and runs on afterwards,
5. a paused machine stays paused after a mode=stop read.

A U2-family product stops the 6510 for every read, so checks 3 and 4 do not apply to it.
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
import targets                                        # noqa: E402
from api import UltimateApi                           # noqa: E402
from assembler import assemble                        # noqa: E402
from report import (Failure, check, detail,           # noqa: E402
                    format_exception, suite_fail, suite_ok, suite_skip, teardown_step)
from wait import wait_until                           # noqa: E402

SUITE = "readmem_mode_test"
PROGRAM = Path(__file__).resolve().parent / "readmem_mode_e2e.asm"

# The mailbox of readmem_mode_e2e.asm.
MAXGAP, PASSES, RESTART = 0xCF00, 0xCF02, 0xCF04
PATTERN_ADDRESS, PATTERN = 0x4000, bytes((i * 7 + 3) & 0xFF for i in range(128))
# 8 KB stops the 6510 for about 10,000 cycles, well inside what the 16-bit timer measures.
READ_LENGTH = 8192
HALT_CYCLES = 200
STOP_CYCLES = 4000
READS_PER_MODE = 5


def passes(device: UltimateApi) -> int:
    return int.from_bytes(device.machine.readmem(PASSES, 2), "little")


def runs(device: UltimateApi) -> bool:
    before = passes(device)
    time.sleep(0.05)
    return passes(device) != before


def longest_gap(device: UltimateApi, mode: str | None) -> int:
    device.machine.writemem(RESTART, b"\x01")
    wait_until(lambda: device.machine.readmem(RESTART, 1)[0] == 0,
               "the program to restart its measurement", timeout=5.0)
    for _ in range(READS_PER_MODE):
        device.machine.readmem(PATTERN_ADDRESS, READ_LENGTH, mode=mode)
    return int.from_bytes(device.machine.readmem(MAXGAP, 2), "little")


def run(args) -> str | None:
    """Run the suite, or answer why this machine cannot run it."""
    if targets.is_cartridge(args.host):
        return "a cartridge stops the 6510 for every read"
    device = UltimateApi(args.host, args.password or None, args.timeout)
    product = device.info().product
    if "Ultimate-II" in product or "1541 Ultimate" in product:
        return f"{product} stops the 6510 for every read"

    failures = []

    def attempt(label, body):
        try:
            with check(label):
                body()
        except Failure as exc:
            failures.append(exc)

    def same_bytes():
        device.machine.writemem(PATTERN_ADDRESS, PATTERN)
        for mode in (None, "live", "stop"):
            got = device.machine.readmem(PATTERN_ADDRESS, len(PATTERN), mode=mode)
            if got != PATTERN:
                raise Failure(f"mode={mode} returned other bytes than were written")

    def refused():
        code, _, body = device.rest.request(
            "GET", "/v1/machine:readmem", params={"address": "4000", "mode": "fast"})
        if code != 400:
            raise Failure(f"mode=fast answered HTTP {code}: {body[:160]!r}")

    def unhalted(mode):
        def body():
            gap = longest_gap(device, mode)
            detail(f"mode={mode}: longest pass {gap} cycles")
            if not 0 < gap < HALT_CYCLES:
                raise Failure(f"longest pass {gap} cycles, expected under {HALT_CYCLES}")
        return body

    def halted():
        gap = longest_gap(device, "stop")
        detail(f"mode=stop: longest pass {gap} cycles")
        if gap <= STOP_CYCLES:
            raise Failure(f"longest pass {gap} cycles, expected over {STOP_CYCLES}")
        if not runs(device):
            raise Failure("the program does not run after the read")

    def stays_paused():
        device.machine.pause()
        try:
            device.machine.readmem(PATTERN_ADDRESS, READ_LENGTH, mode="stop")
            if runs(device):
                raise Failure("the machine runs again after a mode=stop read")
        finally:
            device.machine.resume()
        if not runs(device):
            raise Failure("the program does not run after resume")

    try:
        with check("the measuring program runs"):
            device.machine.reset()
            code, _, body = device.runners.upload("run_prg", assemble(PROGRAM))
            if code != 200:
                raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")
            wait_until(lambda: runs(device), "the program to start", timeout=15.0)
        attempt("the default, live and stop reads return the same bytes", same_bytes)
        attempt("an unknown mode is refused with HTTP 400", refused)
        attempt("a read without mode does not halt the 6510", unhalted(None))
        attempt("a mode=live read does not halt the 6510", unhalted("live"))
        attempt("a mode=stop read halts the 6510, which then runs on", halted)
        attempt("a paused machine stays paused after a mode=stop read", stays_paused)
        if failures:
            raise failures[0]
    finally:
        stopped = teardown_step("stop the program", device.machine.reset)
        if not stopped and sys.exc_info()[0] is None:
            raise Failure("the machine was not put back as it was found")
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description="The mode parameter of machine:readmem.")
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
