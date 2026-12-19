#!/usr/bin/env python3
"""E2E: named suites from VICE's testbench, run on the machine's own 6510, CIAs and VIC-II.

VICE keeps a collection of C64 programs that check how a C64 behaves
(https://sourceforge.net/p/vice-emu/code/HEAD/tree/testprogs/). Each program
marked `exitcode` in its test list writes its verdict to $D7FF: $00 for a pass,
$FF for a failure. On an Ultimate 64 that address is the debug register, which
`machine:debugreg` reads, so a program needs no change to run here.

A cartridge in a real C64 has no such register: there the write goes to the
SID and is lost. On such a machine the suite reads what the program shows
instead. The testbench's convention is a green border for a pass and a red one
for a failure, and the programs of some blocks also print a line that says so.
Reading memory stops the C64's CPU for a moment, which a program that measures
time can notice. So a program that does not pass while the suite watches it
runs once more and is left alone until its time is up, and that run counts.

The list is written for the Ultimate 64, whose CIAs behave as the older 6526.
Programs that depend on that are marked `cia-old` there, and VICE keeps a
second version of most of them for the newer CIAs, named with `new` at the
end. A real C64 has either kind, so when such a program fails there, its
second version runs, and the program passes when either does.

The suite takes VICE's own list for the Ultimate 64 (`u64-testlist.txt`), selects
one block of it by path, and runs every `exitcode` entry: set the register to a
value no program reports, start the program, wait until the register changes.
The time allowed is the cycle count the list gives.

Block `lorenz` is the C64 Emulator Test Suite by Wolfgang Lorenz, public domain:
the 6510's instructions including the undocumented ones, its port, its timing,
and the CIAs' timers and interrupts.

Programs and list are fetched from VICE's repository at a fixed revision and
kept in a cache directory. `--testprogs` uses a local checkout instead.

`vice_testbench_known.txt` lists the programs known to fail, each with the
reason. Such a program is reported as a warning while it fails, and the suite
fails when it passes, so that the entry is removed.

Manual: it needs the network on its first run, changes machine settings, which
it puts back, and takes long.
"""

from __future__ import annotations

import argparse
import fnmatch
import os
import sys
import time
import urllib.request
from dataclasses import dataclass
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                                          # noqa: E402
from api import UltimateApi                                         # noqa: E402
from report import (Failure, check, check_fail, check_ok,   # noqa: E402
                    check_start, check_warn, detail, format_exception,
                    suite_fail, suite_ok, teardown_step)
from rest import retrying_urlopen                                   # noqa: E402

SUITE = "vice_testbench_test"

REVISION = 46550
SOURCE = f"https://svn.code.sf.net/p/vice-emu/code/!svn/bc/{REVISION}/testprogs"
TEST_LIST = "testbench/u64-testlist.txt"
KNOWN_FAILURES = Path(__file__).resolve().parent / "vice_testbench_known.txt"

# Name on the command line -> path below testprogs/.
BLOCKS = {
    "lorenz": "general/Lorenz-2.15/src",
}

PASS = 0x00
FAIL = 0xFF
PENDING = 0x2A          # no program reports this value

PAL_CYCLES_PER_SECOND = 985248
START_ALLOWANCE_SECONDS = 6.0       # reset, BASIC start-up and loading
POLL_SECONDS = 0.2

# Without the debug register: what the program shows.
BORDER = 0xD020
BORDER_PASS = (5, 13)               # green, light green
BORDER_FAIL = (2, 10)               # red, light red
SCREEN = 0x0400
SCREEN_SIZE = 1000
# Block -> the line a program of it prints when it passes.
SCREEN_PASS = {
    "lorenz": "{name} - OK",
}
WATCH_AFTER_SECONDS = 3.0           # no read while the program is being loaded
WATCH_POLL_SECONDS = 1.0
CIA_OLD = "cia-old"                 # the list's mark on a program for the older CIAs

MACHINE_STORE = "U64 Specific Settings"
SETTINGS = (("System Mode", "PAL"), ("Turbo Control", "Off"))


@dataclass(frozen=True)
class Program:
    path: str           # below testprogs/
    cycles: int
    options: tuple[str, ...]

    @property
    def name(self) -> str:
        return self.path.rsplit("/", 1)[-1].removesuffix(".prg")


def parse_list(text: str, directory: str) -> list[Program]:
    """The `exitcode` entries of one directory, in the order of the list."""
    programs = []
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 4 or fields[2] != "exitcode":
            continue
        if fields[0].removeprefix("../").rstrip("/") != directory:
            continue
        programs.append(Program(f"{directory}/{fields[1]}", int(fields[3]), tuple(fields[4:])))
    return programs


def parse_known(text: str) -> dict[str, str]:
    """`path  reason` per line; `#` starts a comment line."""
    known = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            path, _, reason = line.strip().partition(" ")
            known[path] = reason.strip()
    return known


def cache_dir() -> Path:
    root = os.environ.get("XDG_CACHE_HOME")
    return (Path(root) if root else Path.home() / ".cache") / "vice-testprogs" / f"r{REVISION}"


def fetch(path: str, checkout: Path | None, timeout: float) -> bytes:
    """One file below testprogs/, from the checkout or from the cache."""
    if checkout is not None:
        return (checkout / path).read_bytes()
    local = cache_dir() / path
    if not local.exists():
        request = urllib.request.Request(f"{SOURCE}/{path}")
        with retrying_urlopen(request, timeout, idempotent=True) as response:
            data = response.read()
        local.parent.mkdir(parents=True, exist_ok=True)
        partial = local.with_name(local.name + ".part")
        partial.write_bytes(data)
        partial.replace(local)
    return local.read_bytes()


def apply_settings(api: UltimateApi, previous: dict[str, str]) -> None:
    """Set what the programs need, recording each changed value in `previous`."""
    present = api.configs.category(MACHINE_STORE)
    for item, value in SETTINGS:
        if item not in present:
            continue
        current = api.configs.current(MACHINE_STORE, item)
        if current != value:
            previous[item] = current
            api.configs.set(MACHINE_STORE, item, value)


def screen_text(api: UltimateApi) -> str:
    """The text screen as characters, screen codes of letters made upper case."""
    return "".join(chr(code + 0x40) if 1 <= code <= 26 else
                   chr(code) if 32 <= code < 64 else " "
                   for code in (byte & 0x7F for byte in api.machine.readmem(SCREEN, SCREEN_SIZE)))


def shown_verdict(api: UltimateApi, program: Program, block: str) -> int | None:
    """PASS or FAIL as the program shows it, or None while it shows neither."""
    border = api.machine.readmem(BORDER, 1)[0]
    # The VIC-II drives only the low four bits. Anything else in the high ones
    # is not the border register, for example RAM while the I/O is switched off.
    if border & 0xF0 == 0xF0:
        if border & 0x0F in BORDER_FAIL:
            return FAIL
        if border & 0x0F in BORDER_PASS:
            return PASS
    line = SCREEN_PASS.get(block)
    if line is not None and line.format(name=program.name.upper()) in screen_text(api):
        return PASS
    return None


def run_program_shown(api: UltimateApi, program: Program, image: bytes, block: str,
                      watch: bool) -> int | None:
    """The verdict the program shows, or None when it shows none in time.

    With `watch` the suite looks once a second and stops as soon as there is a
    verdict. Without it the program is left alone until its time is up.
    """
    code, _, body = api.runners.upload("run_prg", image)
    if code != 200:
        raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")
    deadline = (time.monotonic() + START_ALLOWANCE_SECONDS
                + program.cycles / PAL_CYCLES_PER_SECOND)
    if watch:
        time.sleep(WATCH_AFTER_SECONDS)
        while time.monotonic() < deadline:
            value = shown_verdict(api, program, block)
            if value is not None:
                return value
            time.sleep(WATCH_POLL_SECONDS)
    else:
        time.sleep(max(0.0, deadline - time.monotonic()))
    value = shown_verdict(api, program, block)
    if value is None:
        api.machine.reset()
    return value


def run_on_real_c64(api: UltimateApi, program: Program, image: bytes,
                    block: str) -> int | None:
    """Watched, and when that does not pass, once more left alone."""
    value = run_program_shown(api, program, image, block, watch=True)
    if value != PASS:
        # Watching may have disturbed it.
        value = run_program_shown(api, program, image, block, watch=False)
    return value


def for_new_cias(program: Program, checkout: Path | None,
                 timeout: float) -> tuple[Program, bytes] | None:
    """The version of a `cia-old` program for the newer CIAs, where VICE has one."""
    if CIA_OLD not in program.options:
        return None
    twin = Program(program.path.removesuffix(".prg") + "new.prg", program.cycles,
                   program.options)
    try:
        return twin, fetch(twin.path, checkout, timeout)
    except (OSError, Failure):
        return None


def run_program(api: UltimateApi, image: bytes, cycles: int) -> int | None:
    """The value the program wrote to $D7FF, or None when it wrote nothing in time."""
    api.machine.set_debugreg(f"{PENDING:02X}")
    code, _, body = api.runners.upload("run_prg", image)
    if code != 200:
        raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")
    deadline = time.monotonic() + START_ALLOWANCE_SECONDS + cycles / PAL_CYCLES_PER_SECOND
    while time.monotonic() < deadline:
        value = int(api.machine.debugreg() or f"{PENDING:02X}", 16)
        if value != PENDING:
            return value
        time.sleep(POLL_SECONDS)
    # It may still write its verdict, which the next program must not inherit.
    api.machine.reset()
    return None


def judge(program: Program, value: int | None, known: dict[str, str]) -> bool:
    """Close the program's check; False when the suite has to fail for it."""
    reason = known.get(program.path)
    if value == PASS:
        if reason is None:
            check_ok()
            return True
        check_fail(f"passes, but is listed as known to fail ({reason}): "
                   f"remove it from {KNOWN_FAILURES.name}")
        return False
    if value is None:
        what = "no verdict in time"
    else:
        what = "failed" if value == FAIL else f"reported ${value:02X}"
    if reason is not None:
        check_warn(f"{what}; known: {reason}")
        return True
    check_fail(what)
    return False


def run(args) -> None:
    """Run the suite."""
    checkout = Path(args.testprogs) if args.testprogs else None
    directory = BLOCKS[args.block]
    listing = fetch(TEST_LIST, checkout, args.timeout).decode("latin-1")
    programs = [program for program in parse_list(listing, directory)
                if fnmatch.fnmatch(program.name, args.filter)]
    if not programs:
        raise Failure(f"no program in block {args.block} matches {args.filter!r}")
    if args.list:
        for program in programs:
            print(program.path, program.cycles, *program.options)
        return None
    known = parse_known(KNOWN_FAILURES.read_text(encoding="utf-8"))

    api = UltimateApi(args.host, args.password or None, args.timeout)
    register = api.machine.debugreg() is not None
    if not register:
        detail("no debug register on this machine: reading border and screen instead")
        known = {}                  # the list is about the Ultimate 64's own C64

    with check(f"fetch {len(programs)} programs of VICE r{REVISION}"):
        images = {program.path: fetch(program.path, checkout, args.timeout)
                  for program in programs}

    failed = []
    previous: dict[str, str] = {}
    try:
        if register:                # a cartridge's C64 is what it is
            with check("the machine runs as a PAL C64 at 1 MHz"):
                apply_settings(api, previous)
        for program in programs:
            check_start(f"{args.block}: {program.name}")
            try:
                image = images[program.path]
                if register:
                    value = run_program(api, image, program.cycles)
                else:
                    value = run_on_real_c64(api, program, image, args.block)
                    twin = None if value == PASS else for_new_cias(program, checkout,
                                                                   args.timeout)
                    if twin is not None and run_on_real_c64(api, *twin, args.block) == PASS:
                        detail(f"passes as {twin[0].name}: this C64 has the newer CIAs")
                        value = PASS
            except Exception as exc:
                check_fail(format_exception(exc))
                raise
            if not judge(program, value, known):
                failed.append(program.name)
    finally:
        restored = [teardown_step(f"restore {item}",
                                  lambda item=item, value=value:
                                  api.configs.set(MACHINE_STORE, item, value))
                    for item, value in previous.items()]
        restored.append(teardown_step("stop the program", api.machine.reset))
        if not all(restored) and sys.exc_info()[0] is None:
            raise Failure("the machine was not put back as it was found")
    if failed:
        detail("not as expected: " + ", ".join(failed))
        raise Failure(f"{len(failed)} of {len(programs)} programs not as expected")
    return None


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Run a named suite of VICE's testbench on an Ultimate 64, "
                    "or on a C64 through its Ultimate cartridge.")
    cli.add_device_arguments(parser)
    parser.add_argument("--block", choices=sorted(BLOCKS), default="lorenz",
                        help="which part of VICE's test list to run (default: %(default)s)")
    parser.add_argument("--filter", default="*", metavar="GLOB",
                        help="only programs whose name matches, for example 'cia*'")
    parser.add_argument("--testprogs", default="", metavar="DIR",
                        help="a local checkout of VICE's testprogs instead of a download")
    parser.add_argument("--list", action="store_true",
                        help="print the selected programs and stop")
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:            # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    if not args.list:
        suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
