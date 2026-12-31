#!/usr/bin/env python3
"""The Software IEC drive answers an ATN whose CLK pulse is short, as IDEDOS sends one.

IDEDOS 0.91 (IDE64), before it opens a file, takes ATN and CLK together, lets go of
CLK 12 cycles later and waits for every device to release DATA, as for a byte, then
releases ATN without sending one. A drive that looks at CLK only 20 us after ATN misses
the pulse and holds DATA low until IDEDOS gives up: DEVICE NOT PRESENT, for every device
on the bus, whichever one the C64 asked for. A badline inside the pulse stretches it past
20 us, so on a real C64 that happened only on some accesses.

iec_atn_pulse.asm sends the pulse from the C64's own code, in the lower border where no
badline stretches it, with IDEDOS's timing and with longer ones, and reports whether DATA
was pulled at once and how long it stayed low after CLK was released.

Needs the Software IEC drive; the suite turns its serial bus side on for the run. Drive
emulations on the bus may stay on: a 1541 releases DATA within about a millisecond.
"""
import argparse
import sys
import time
import traceback
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                          if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import profiles  # noqa: E402
from api import UltimateApi  # noqa: E402
from assembler import assemble  # noqa: E402
from config_snapshot import Snapshot  # noqa: E402
from report import Failure, check, detail, section, suite_fail, suite_ok, teardown_step  # noqa: E402

SUITE = "atn_pulse_test"
# CLK hold settings for iec_atn_pulse.asm: 0 is IDEDOS's 12 cycles, n is 10 + 5n cycles.
# Below the standard profile only IDEDOS's own pulse runs.
HOLDS = (0, 1, 2, 4, 8) if profiles.includes(profiles.STANDARD) else (0,)
TRIES = 10
STEP_CYCLES = 11
# The longest DATA may stay low after CLK is released: a 1541 emulation takes up to about
# 0.9 ms, IDEDOS itself waits about 25 ms before it tries again.
LIMIT_CYCLES = 5000


def pulse_cycles(hold):
    return 12 if hold == 0 else 10 + 5 * hold


class Pulser:
    """Drives iec_atn_pulse.asm through its $c000 mailbox."""

    def __init__(self, api):
        self.api = api

    def start(self):
        self.api.machine.close_menu_from_anywhere()
        self.api.machine.writemem(0xc000, bytes(6))
        self.api.runners.upload("run_prg", assemble(Path(__file__).with_name("iec_atn_pulse.asm")))
        deadline = time.monotonic() + 15
        while self.api.machine.readmem(0xc001, 1) != b"\xa5":
            if time.monotonic() > deadline:
                raise Failure("the pulse program did not start")
            time.sleep(.05)

    def pulse(self, hold):
        """One pulse: whether a device pulled DATA at once, and the cycles DATA stayed low
        after CLK was released (None: still low after about 45 ms)."""
        self.api.machine.writemem(0xc002, bytes([hold, 0, 0, 0]))
        self.api.machine.writemem(0xc000, b"\x01")
        # Waited blind: a memory read halts the C64 and would stretch the timing under test.
        time.sleep(0.15)
        state = self.api.machine.readmem(0xc000, 6)
        if state[0]:
            time.sleep(1.0)
            state = self.api.machine.readmem(0xc000, 6)
            if state[0]:
                raise Failure("the pulse program did not finish")
        steps = state[4] | (state[5] << 8)
        return not (state[3] & 0x80), None if steps == 0xFFFF else steps * STEP_CYCLES


def run(args):
    api = UltimateApi(args.host, args.password, args.timeout)
    saved = Snapshot(args.host, {"SoftIEC Drive Settings": api.configs.category("SoftIEC Drive Settings")})
    pulser = Pulser(api)
    try:
        api.configs.set("SoftIEC Drive Settings", "IEC Drive", "Enabled")
        pulser.start()
        failed = []
        section("ATN with a short CLK pulse")
        for hold in HOLDS:
            label = f"CLK held {pulse_cycles(hold)} cycles after ATN, {TRIES} times"

            def pulses(hold=hold):
                worst = 0
                for attempt in range(1, TRIES + 1):
                    answered, low = pulser.pulse(hold)
                    if not answered:
                        raise Failure(f"try {attempt}: no device pulled DATA when ATN came")
                    if low is None:
                        raise Failure(f"try {attempt}: DATA was still held 45 ms after CLK was released")
                    if low > LIMIT_CYCLES:
                        raise Failure(f"try {attempt}: DATA was held {low} cycles after CLK was released")
                    worst = max(worst, low)
                detail(f"DATA released at most {worst} cycles after CLK")
            try:
                with check(label):
                    pulses()
            except Failure:
                failed.append(label)
        if failed:
            raise Failure(f"{len(failed)} checks failed: {'; '.join(failed)}")
        return True
    finally:
        def restore_config():
            _, refused = saved.restore(api)
            if refused:
                raise Failure(f"Settings restoration refused: {refused}")
        cleanup_ok = True
        for label, action in (("restore drive settings", restore_config),
                              ("return C64 to BASIC", lambda: api.machine.reset(force=True))):
            cleanup_ok = teardown_step(label, action) and cleanup_ok
        if not cleanup_ok:
            raise Failure("Hardware test cleanup incomplete")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    cli.add_device_arguments(parser)
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:
        traceback.print_exc()
        suite_fail(SUITE, str(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
