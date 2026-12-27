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

An entry of the list can ask for more than the program: a RAM expansion of a
given size, the older or the newer SID, an NTSC machine, a disk image in drive
8. The suite sets the machine up for each program accordingly, and to a PAL C64
at 1 MHz without a RAM expansion where the entry asks for nothing. A program
whose entry asks for something this machine cannot be set to is skipped, with
the reason. An entry can also say that the program is expected to fail or to
report nothing, and then that is what counts as a pass.

Block `lorenz` is the C64 Emulator Test Suite by Wolfgang Lorenz, public domain:
the 6510's instructions including the undocumented ones, its port, its timing,
and the CIAs' timers and interrupts. The other blocks are VICE's own
directories: `cpu`, `cia`, `interrupts`, `vicii`, `sid`, `drive` (with `vdrive`),
`memory` (REU and GeoRAM) and `general` (what is left, with the testbench's
self-test).

Block `hangman` is not VICE's: the Hangman Suite, the five tests of FPGA-Fixx0r
V1.0 (https://csdb.dk/release/?id=266664) as one program each. Its source is
`hangman_suite.asm` next to this file, which says what the tests check and
where they come from, and the suite assembles it. Its list is in this file.
The four tests that depend on the VIC-II run on a PAL and on an NTSC machine,
the fifth with either kind of SID. The fifth is the weak one: its limit is
the release's, and the source says what has been measured against it.

Programs and list are fetched from VICE's repository at a fixed revision, each
file once, and kept in a cache directory; a run that finds them there needs no
network. `vice_testbench_sha256.txt` holds the SHA-256 of every file the suite
uses at that revision. A file is used only when it matches, whether it was
just fetched or comes from the cache, and one in the cache that does not match
is fetched again. `--testprogs` uses a local checkout instead, as it is.
`--write-checksums` writes the list anew, for a change of the revision.

`vice_testbench_known.txt` lists the programs known to fail, each with the
reason. Such a program is reported as a warning while it fails, and the suite
fails when it passes, so that the entry is removed. A reason that begins with
`varies:` is for a program that passes in one run and fails in the next: it is
a warning when it fails and nothing when it passes. The entries about the
machine's own SID hold only while the programs meet that SID: with
`--sid sockets` they are left out, and a program is judged as the list of
VICE expects it from a chip.

Manual: it needs the network on its first run, changes machine settings, which
it puts back, and takes long.
"""

from __future__ import annotations

import argparse
import fnmatch
import hashlib
import os
import posixpath
import sys
import time
import urllib.error
import urllib.request
from dataclasses import dataclass
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                                          # noqa: E402
from assembler import assemble                                      # noqa: E402
from api import UltimateApi                                         # noqa: E402
from report import (Failure, check, check_fail, check_ok,   # noqa: E402
                    check_skip, check_start, check_warn, detail, format_exception,
                    suite_fail, suite_ok, teardown_step)
from rest import retrying_urlopen                                   # noqa: E402

SUITE = "vice_testbench_test"

REVISION = 46550
SOURCE = f"https://svn.code.sf.net/p/vice-emu/code/!svn/bc/{REVISION}/testprogs"
TEST_LIST = "testbench/u64-testlist.txt"
KNOWN_FAILURES = Path(__file__).resolve().parent / "vice_testbench_known.txt"
# How the reason of a known failure begins when the program does not fail in every run.
VARIES = "varies:"
# How the reason of a known failure begins when it is the machine's own SID that fails.
OWN_SID = "fails with the machine's own SID"
CHECKSUMS = Path(__file__).resolve().parent / "vice_testbench_sha256.txt"

# Name on the command line -> the directories below testprogs/ it covers. A
# program belongs to the block with the longest directory that holds it.
BLOCKS = {
    "lorenz": ("general/Lorenz-2.15/src",),
    "cpu": ("CPU",),
    "cia": ("CIA",),
    "interrupts": ("interrupts",),
    "vicii": ("VICII",),
    "sid": ("SID",),
    "drive": ("drive", "vdrive"),
    "memory": ("REU", "GEO-RAM", "memory-expansions"),
    "general": ("C64", "general", "testbench/selftest"),
    "hangman": ("hangman",),
}

# The Hangman Suite: one source, one program per test, and its list in the
# form of VICE's. The time allowed is about three times what a run takes.
HANGMAN_SOURCE = Path(__file__).resolve().parent / "hangman_suite.asm"
HANGMAN_TESTS = {"hangman/ram0000.prg": 1, "hangman/ram0001.prg": 2,
                 "hangman/openbus-de00.prg": 3, "hangman/colourram.prg": 4,
                 "hangman/sidbus.prg": 5}
HANGMAN_LIST = """
../hangman/,ram0000.prg,exitcode,40000000,vicii-pal
../hangman/,ram0000.prg,exitcode,40000000,vicii-ntsc
../hangman/,ram0001.prg,exitcode,40000000,vicii-pal
../hangman/,ram0001.prg,exitcode,40000000,vicii-ntsc
../hangman/,openbus-de00.prg,exitcode,40000000,vicii-pal
../hangman/,openbus-de00.prg,exitcode,40000000,vicii-ntsc
../hangman/,colourram.prg,exitcode,40000000,vicii-pal
../hangman/,colourram.prg,exitcode,40000000,vicii-ntsc
../hangman/,sidbus.prg,exitcode,30000000,sid-old
../hangman/,sidbus.prg,exitcode,30000000,sid-new
"""

PASS = 0x00
FAIL = 0xFF
PENDING = 0x2A          # no program reports this value

PAL_CYCLES_PER_SECOND = 985248
START_ALLOWANCE_SECONDS = 6.0       # reset, BASIC start-up and loading
POLL_SECONDS = 0.2

# Without the debug register: what the program shows.
BORDER = 0xD020
GEORAM = "geo512k"
BASIC_START = 0x0801
BASIC_END_POINTERS = 0x002D         # start of variables, of arrays, and their end
KEYBOARD_BUFFER = 0x0277
KEYBOARD_COUNT = 0x00C6
BASIC_READY_SECONDS = 20.0
SCREEN_COLUMNS = 40
SCREEN_LINES_SHOWN = 12
BORDER_PASS = (5, 13)               # green, light green
BORDER_FAIL = (2, 10)               # red, light red
SCREEN = 0x0400
SCREEN_SIZE = 1000
# Block -> the line a program of it prints when it passes.
SCREEN_PASS = {
    "lorenz": "{name} - OK",
}
# Program -> the line it prints when it passes, where it shows nothing else:
# this one is BASIC and only writes to $D7FF.
SCREEN_PASS_OF = {
    "general/fuxxortest/test-fuxxored.prg": "APPARENTLY IT WORKS!",
}
WATCH_AFTER_SECONDS = 3.0           # no read while the program is being loaded
WATCH_POLL_SECONDS = 1.0
CIA_OLD = "cia-old"                 # the list's mark on a program for the older CIAs

MACHINE_STORE = "U64 Specific Settings"
C64_STORE = "C64 and Cartridge Settings"
SID_STORE = "UltiSID Configuration"
SOCKET_STORE = "SID Sockets Configuration"
ADDRESS_STORE = "SID Addressing"
SID_ADDRESS = "$D400"               # where every program looks for the SID
SID_ASIDE = "$D440"                 # where the machine's own SID goes while a chip is used
MODE = (MACHINE_STORE, "System Mode")
EXPANSION = (C64_STORE, "RAM Expansion Unit")
# What a program finds unless its entry in the list asks for something else.
# A machine that lacks one of these items is what it is.
# The SID is the machine's own, alone at its address: a chip in a socket would
# answer there as well, and with the sockets off and the machine's own SID
# elsewhere nothing would.
NO_SOCKETS = {(SOCKET_STORE, "SID Socket 1"): "Disabled",
              (SOCKET_STORE, "SID Socket 2"): "Disabled"}
DEFAULTS = {
    MODE: "PAL",
    (MACHINE_STORE, "Turbo Control"): "Off",
    EXPANSION: "Disabled",
    (ADDRESS_STORE, "UltiSID 1 Address"): SID_ADDRESS,
    **NO_SOCKETS,
}
# Option in the list -> the settings it stands for.
REU_SIZES = {"reu128k": "128 KB", "reu256k": "256 KB", "reu512k": "512 KB", "reu1m": "1 MB",
             "reu2m": "2 MB", "reu4m": "4 MB", "reu8m": "8 MB", "reu16m": "16 MB"}
# A program for one kind of SID gets the machine's own SID as that kind.
OPTION_SETTINGS = {
    "vicii-ntsc": {MODE: "NTSC"},
    # The GeoRAM is as large as the REU is set to be.
    "geo512k": {EXPANSION: "GeoRAM Mode", (C64_STORE, "REU Size"): "512 KB"},
    "sid-old": {(SID_STORE, "UltiSID 1 Combined Waveforms"): "6581",
                (SID_STORE, "UltiSID 1 Filter Curve"): "6581"},
    "sid-new": {(SID_STORE, "UltiSID 1 Combined Waveforms"): "8580",
                (SID_STORE, "UltiSID 1 Filter Curve"): "8580 Lo"},
    **{option: {EXPANSION: "Enabled", (C64_STORE, "REU Size"): size}
       for option, size in REU_SIZES.items()},
}
SID_KINDS = ("sid-old", "sid-new")
# Options that name a chip of the C64 itself. A real C64 has the one or the other.
CHIP_OPTIONS = (CIA_OLD, "sid-old", "sid-new", "vicii-ntsc", "vicii-old", "vicii-new")

DRIVE = "a"
# Option in the list -> the type the image is mounted as, and the drive it needs.
IMAGE_OPTIONS = {"mountd64": ("d64", "1541"), "mountg64": ("g64", "1541"),
                 "mountd81": ("d81", "1581")}
# A disk a program has just written to counts as modified until the drive has
# put the writes into the image, and the device refuses to change it meanwhile.
DISK_SETTLE_SECONDS = 30.0
DISK_MODIFIED = 403
EXPECT_FAILURE = "expect:error"
EXPECT_NOTHING = "expect:timeout"
RERUN = ("rerun on failure", "re-run on failure")   # in a comment of the list


@dataclass(frozen=True)
class Program:
    path: str           # below testprogs/
    cycles: int
    options: tuple[str, ...]
    label: str          # what the report and --filter call it
    variant: str = ""   # the options that tell it from another entry for the same program

    @property
    def name(self) -> str:
        return self.path.rsplit("/", 1)[-1].removesuffix(".prg")

    @property
    def image(self) -> tuple[str, str] | None:
        """The disk image the entry asks for: (option, path below testprogs/)."""
        for option in self.options:
            kind, _, file = option.partition(":")
            if kind in IMAGE_OPTIONS:
                return kind, posixpath.normpath(
                    posixpath.join(posixpath.dirname(self.path), file))
        return None

    @property
    def key(self) -> str:
        """What the list of known failures calls it: the path, and the image if any."""
        mounts = [option for option in self.options if option.partition(":")[0] in IMAGE_OPTIONS]
        return ",".join([self.path, *mounts, *([self.variant] if self.variant else [])])

    @property
    def rerun(self) -> bool:
        return any(option.startswith("comment:") and option.rstrip().endswith(RERUN)
                   for option in self.options)


def block_of(directory: str) -> tuple[str, str] | None:
    """The block a directory of the list belongs to, and its path inside the block."""
    best = None
    for block, roots in BLOCKS.items():
        for root in roots:
            if directory == root or directory.startswith(root + "/"):
                if best is None or len(root) > len(best[2]):
                    best = (block, directory[len(root):].lstrip("/"), root)
    return None if best is None else best[:2]


def parse_list(text: str, block: str) -> list[Program]:
    """The `exitcode` entries of one block, in the order of the list."""
    programs = []
    for line in text.splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 4 or fields[2] != "exitcode":
            continue
        # The list names directories as seen from testprogs/testbench.
        directory = posixpath.normpath(posixpath.join("testbench", fields[0]))
        found = block_of(directory)
        if found is None or found[0] != block:
            continue
        options = tuple(fields[4:])
        label = posixpath.join(found[1], fields[1].removesuffix(".prg"))
        images = [option.partition(":")[2] for option in options
                  if option.partition(":")[0] in IMAGE_OPTIONS]
        if images:
            label += f" ({posixpath.basename(images[0])})"
        programs.append(Program(f"{directory}/{fields[1]}", int(fields[3]), options, label))
    labels = [program.label for program in programs]
    # The same program for more than one kind of machine: the options name the kind.
    programs = [program if labels.count(program.label) == 1 else
                Program(program.path, program.cycles, program.options,
                        f"{program.label} ({' '.join(program.options)})",
                        ",".join(program.options))
                for program in programs]
    labels = [program.label for program in programs]
    twice = sorted({label for label in labels if labels.count(label) > 1})
    if twice:
        raise Failure(f"block {block}: more than one entry is called {', '.join(twice)}")
    return programs


def parse_known(text: str) -> dict[str, str]:
    """`path  reason` per line; `#` starts a comment line. See VARIES for a reason."""
    known = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            path, _, reason = line.strip().partition(" ")
            known[path] = reason.strip()
    return known


def known_for(known: dict[str, str], sid: str) -> dict[str, str]:
    """The known failures that hold with the SID the programs meet.

    `sid` is what --sid says. A chip in a socket is not the machine's own SID,
    so what is known of that one says nothing here: left in, such an entry
    would fail the suite for a chip that passes, and ask for its removal, and
    it would turn a chip's failure into a warning.
    """
    if sid == "own":
        return known
    return {path: reason for path, reason in known.items() if not reason.startswith(OWN_SID)}


def cache_dir() -> Path:
    root = os.environ.get("XDG_CACHE_HOME")
    return (Path(root) if root else Path.home() / ".cache") / "vice-testprogs" / f"r{REVISION}"


def parse_checksums(text: str) -> dict[str, str]:
    """`sha256  path` per line, as sha256sum writes it; `#` starts a comment line."""
    sums = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            digest, _, path = line.strip().partition(" ")
            sums[path.strip()] = digest
    return sums


@dataclass
class Testprogs:
    """VICE's testprogs/ at the fixed revision: a local checkout, or the cache."""
    checkout: Path | None
    timeout: float
    sums: dict[str, str] | None     # path -> SHA-256; None: take what the repository has

    def has(self, path: str) -> bool:
        if path in HANGMAN_TESTS:
            return True
        if self.checkout is not None:
            return (self.checkout / path).is_file()
        return self.sums is None or path in self.sums

    def _download(self, path: str, local: Path) -> bytes:
        request = urllib.request.Request(f"{SOURCE}/{path}")
        with retrying_urlopen(request, self.timeout, idempotent=True) as response:
            data = response.read()
        expected = None if self.sums is None else self.sums[path]
        if expected is not None and hashlib.sha256(data).hexdigest() != expected:
            raise Failure(f"{path} as fetched is not the file {CHECKSUMS.name} "
                          f"lists for r{REVISION}")
        local.parent.mkdir(parents=True, exist_ok=True)
        partial = local.with_name(local.name + ".part")
        partial.write_bytes(data)
        partial.replace(local)
        return data

    def fetch(self, path: str) -> bytes:
        """One file below testprogs/. FileNotFoundError when VICE has no such file."""
        if path in HANGMAN_TESTS:
            return assemble(HANGMAN_SOURCE, {"TEST": HANGMAN_TESTS[path]})
        if self.checkout is not None:
            return (self.checkout / path).read_bytes()
        if not self.has(path):
            raise FileNotFoundError(path)
        local = cache_dir() / path
        if local.exists():
            data = local.read_bytes()
            if self.sums is None or hashlib.sha256(data).hexdigest() == self.sums[path]:
                return data
            detail(f"{path} in the cache is not the file of r{REVISION}: fetching it again")
        try:
            return self._download(path, local)
        except urllib.error.HTTPError as exc:
            if exc.code == 404 and self.sums is None:
                raise FileNotFoundError(path) from exc
            raise


def twin_path(path: str) -> str:
    """Where VICE keeps the version of a `cia-old` program for the newer CIAs."""
    return path.removesuffix(".prg") + "new.prg"


def write_checksums(timeout: float) -> None:
    """Fetch every file the suite can use and write their SHA-256 to CHECKSUMS."""
    testprogs = Testprogs(None, timeout, None)
    listing = testprogs.fetch(TEST_LIST).decode("latin-1")
    wanted = {TEST_LIST}
    for block in BLOCKS:
        for program in parse_list(listing, block):      # none of the Hangman Suite's there
            wanted.add(program.path)
            if program.image:
                wanted.add(program.image[1])
            if CIA_OLD in program.options:
                wanted.add(twin_path(program.path))
    lines = [f"# SHA-256 of the files of VICE's testprogs/ at r{REVISION} that the suite uses.",
             f"# Written by {Path(__file__).name} --write-checksums; do not edit."]
    for path in sorted(wanted):
        try:
            data = testprogs.fetch(path)
        except FileNotFoundError:
            print(f"not in VICE's repository: {path}")
            continue
        lines.append(f"{hashlib.sha256(data).hexdigest()}  {path}")
    CHECKSUMS.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"{len(lines) - 2} files listed in {CHECKSUMS.name}")


def use_socketed_sids(api: UltimateApi) -> None:
    """Have the programs meet the chips in the SID sockets instead of the machine's own SID.

    A program for one kind of SID gets the socket that holds that kind, a
    program that asks for none the first socket that holds a chip. A kind no
    socket holds cannot be set, and its programs are skipped.
    """
    sockets = api.configs.category(SOCKET_STORE)
    holds = {number: str(sockets.get(f"SID Detected Socket {number}", "")) for number in (1, 2)}

    def socket(number: int) -> dict[tuple[str, str], str]:
        return {(SOCKET_STORE, f"SID Socket {number}"): "Enabled",
                (SOCKET_STORE, f"SID Socket {3 - number}"): "Disabled",
                (ADDRESS_STORE, f"SID Socket {number} Address"): SID_ADDRESS,
                (ADDRESS_STORE, "UltiSID 1 Address"): SID_ASIDE}

    for option, chip in (("sid-old", "6581"), ("sid-new", "8580")):
        found = [number for number, held in holds.items() if held == chip]
        OPTION_SETTINGS[option] = (socket(found[0]) if found
                                   else {(SOCKET_STORE, f"a {chip} in a socket"): ""})
    filled = [number for number, held in holds.items() if held in ("6581", "8580")]
    if not filled:
        raise Failure(f"no SID chip in a socket of this machine: {holds}")
    DEFAULTS.update(socket(filled[0]))
    detail("SID: the chips in the sockets, " + ", ".join(
        f"socket {number} {held or 'empty'}" for number, held in holds.items()))


class Settings:
    """The machine's settings as the programs need them, and the way back."""

    def __init__(self, api: UltimateApi) -> None:
        self._api = api
        self._stores: dict[str, dict[str, object]] = {}
        self._now: dict[tuple[str, str], str] = {}
        self.found: dict[tuple[str, str], str] = {}     # what was changed, as it was found

    def has(self, key: tuple[str, str]) -> bool:
        store, item = key
        if store not in self._stores:
            try:
                self._stores[store] = self._api.configs.category(store)
            except Failure:
                self._stores[store] = {}        # this machine has no such store
        return item in self._stores[store]

    def put(self, key: tuple[str, str], value: str) -> None:
        store, item = key
        if key not in self._now:
            self._now[key] = self._api.configs.current(store, item)
        if self._now[key] != value:
            self.found.setdefault(key, self._now[key])
            self._api.configs.set(store, item, value)
            self._now[key] = value

    def prepare(self, program: Program) -> str | None:
        """Set the machine up for a program; the option it cannot be set to, if any."""
        wanted = {key: value for key, value in DEFAULTS.items() if self.has(key)}
        for option in program.options:
            for key, value in OPTION_SETTINGS.get(option, {}).items():
                if not self.has(key):
                    if option in SID_KINDS and not self._stores[key[0]]:
                        # No SID of its own to set: the machine has the SID
                        # chip it has, as it has the CIAs it has.
                        continue
                    return option
                wanted[key] = value
        for key, value in wanted.items():
            self.put(key, value)
        return None


class Drive:
    """Drive 8 with the image a program asks for, and the way back."""

    def __init__(self, api: UltimateApi) -> None:
        self._api = api
        self._found = None          # the drive as it was, once it has been touched
        self._type = ""
        self._loaded = False

    def _touch(self) -> None:
        if self._found is None:
            self._found = self._api.drives.get(DRIVE)
            self._type = self._found.type
            if not self._found.enabled:
                self._api.drives.on(DRIVE)

    def _change(self, action: str, **request) -> None:
        """Take the disk out or put one in, waiting while the last one is being written."""
        path = f"/v1/drives/{DRIVE}:{action}"
        deadline = time.monotonic() + DISK_SETTLE_SECONDS
        while True:
            code, _, body = self._api.rest.request(path=path, **request)
            if code == 200:
                return
            if code != DISK_MODIFIED or time.monotonic() >= deadline:
                raise Failure(f"{path} returned HTTP {code}: {body[:160]!r}")
            time.sleep(1.0)

    def _take_out(self) -> None:
        # The program that used the disk may still be writing to it.
        self._api.machine.reset()
        try:
            self._change("remove", method="PUT")
        except Failure:
            # Some of what the program wrote cannot be stored in the image, and the
            # disk stays modified. It is this run's own copy: give the changes up.
            self._change("unlink", method="PUT")
            self._change("remove", method="PUT")
        self._loaded = False

    def prepare(self, kind: str | None, image: bytes | None) -> None:
        """Put the image in, or take out the one an earlier program got."""
        if self._loaded:
            self._take_out()
        if kind is None:
            return
        self._touch()
        mount_as, drive_type = IMAGE_OPTIONS[kind]
        if self._type != drive_type:
            self._api.drives.set_mode(DRIVE, drive_type)
            self._type = drive_type
        # A fresh copy each time: some programs write to their disk.
        self._change("mount", method="POST", params={"type": mount_as}, body=image,
                     headers={"Content-Type": "application/octet-stream"})
        self._loaded = True

    def restore(self) -> list[bool]:
        found = self._found
        if found is None:
            return []
        steps = [teardown_step("take the test's disk out", self._take_out)] if self._loaded else []
        if self._type != found.type:
            steps.append(teardown_step(f"make drive {DRIVE} a {found.type} again", lambda:
                                       self._api.drives.set_mode(DRIVE, found.type)))
        if found.mounted:
            steps.append(teardown_step(f"put {found.image_file} back in", lambda:
                                       self._api.drives.mount(DRIVE, posixpath.join(
                                           found.image_path, found.image_file))))
        if not found.enabled:
            steps.append(teardown_step(f"switch drive {DRIVE} off again", lambda:
                                       self._api.drives.off(DRIVE)))
        return steps


def screen_text(api: UltimateApi) -> str:
    """The text screen as characters, screen codes of letters made upper case."""
    return "".join(chr(code + 0x40) if 1 <= code <= 26 else
                   chr(code) if 32 <= code < 64 else " "
                   for code in (byte & 0x7F for byte in api.machine.readmem(SCREEN, SCREEN_SIZE)))


# What the screen held when a program last ended without showing a pass.
shown_last: list[str] = []


def screen_lines(api: UltimateApi) -> list[str]:
    """The text screen's lines that hold something, at most SCREEN_LINES_SHOWN."""
    text = screen_text(api)
    lines = [text[at:at + SCREEN_COLUMNS].rstrip() for at in range(0, len(text), SCREEN_COLUMNS)]
    return [line for line in lines if line.strip()][-SCREEN_LINES_SHOWN:]


def start(api: UltimateApi, program: Program, image: bytes) -> None:
    """Load a program and run it."""
    if GEORAM not in program.options:
        code, _, body = api.runners.upload("run_prg", image)
        if code != 200:
            raise Failure(f"runners:run_prg returned HTTP {code}: {body[:160]!r}")
        return
    # The device loads a program through a cartridge of its own, and when it
    # puts the configured one back afterwards a GeoRAM stays switched off
    # until the next reset (GideonZ/1541ultimate#400). So the program is
    # written into memory as a LOAD would leave it, and RUN is typed.
    # The READY. to wait for is the one after the reboot, so the screen is
    # wiped first: BASIC clears the program at $0801 on its way up, and a
    # program written before that would be gone.
    api.machine.writemem(SCREEN, bytes([0x20]) * SCREEN_SIZE)
    api.machine.reboot()        # the GeoRAM comes with the cartridge, at a reboot
    deadline = time.monotonic() + BASIC_READY_SECONDS
    while "READY." not in screen_text(api):
        if time.monotonic() > deadline:
            raise Failure("the C64 did not come up to READY. after a reboot")
        time.sleep(0.5)
    address = int.from_bytes(image[:2], "little")
    if address not in (BASIC_START - 1, BASIC_START):
        raise Failure(f"{program.name} loads to ${address:04X}, not to the start of BASIC")
    end = (address + len(image) - 2).to_bytes(2, "little")
    api.machine.writemem(address, image[2:])
    api.machine.writemem(BASIC_END_POINTERS, end * 3)
    api.machine.writemem(KEYBOARD_BUFFER, b"RUN\r")
    api.machine.writemem(KEYBOARD_COUNT, bytes([4]))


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
    line = SCREEN_PASS_OF.get(program.path, SCREEN_PASS.get(block))
    if line is not None and line.format(name=program.name.upper()) in screen_text(api):
        return PASS
    return None


def run_program_shown(api: UltimateApi, program: Program, image: bytes, block: str,
                      watch: bool) -> int | None:
    """The verdict the program shows, or None when it shows none in time.

    With `watch` the suite looks once a second and stops as soon as there is a
    verdict. Without it the program is left alone until its time is up.
    """
    start(api, program, image)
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
    shown_last[:] = [] if value == PASS else screen_lines(api)
    if value is None:
        api.machine.reset()
    return value


def run_on_real_c64(api: UltimateApi, program: Program, image: bytes,
                    block: str) -> int | None:
    """Watched, and when that does not pass, once more left alone."""
    if EXPECT_NOTHING in program.options:
        # Such a program turns the border green before it stops for good, and
        # red when it goes on. Green is therefore not a report, and looking
        # for it early would end the run before the program has stopped.
        value = run_program_shown(api, program, image, block, watch=False)
        if value == PASS:
            api.machine.reset()
            return None
        return value
    value = run_program_shown(api, program, image, block, watch=True)
    if value != PASS:
        # Watching may have disturbed it.
        value = run_program_shown(api, program, image, block, watch=False)
    return value


def for_new_cias(program: Program, testprogs: Testprogs) -> tuple[Program, bytes] | None:
    """The version of a `cia-old` program for the newer CIAs, where VICE has one."""
    if CIA_OLD not in program.options or not testprogs.has(twin_path(program.path)):
        return None
    twin = Program(twin_path(program.path), program.cycles,
                   program.options, program.label + "new")
    return twin, testprogs.fetch(twin.path)


def run_program(api: UltimateApi, program: Program, image: bytes) -> int | None:
    """The value the program wrote to $D7FF, or None when it wrote nothing in time."""
    api.machine.set_debugreg(f"{PENDING:02X}")
    start(api, program, image)
    deadline = (time.monotonic() + START_ALLOWANCE_SECONDS
                + program.cycles / PAL_CYCLES_PER_SECOND)
    while time.monotonic() < deadline:
        value = int(api.machine.debugreg() or f"{PENDING:02X}", 16)
        if value != PENDING:
            # A program writes its verdict last, so what it printed is complete.
            shown_last[:] = [] if value == PASS else screen_lines(api)
            return value
        time.sleep(POLL_SECONDS)
    shown_last[:] = screen_lines(api)
    # It may still write its verdict, which the next program must not inherit.
    api.machine.reset()
    return None


def outcome(value: int | None) -> str:
    if value is None:
        return "no verdict in time"
    if value == PASS:
        return "passes"
    return "failed" if value == FAIL else f"reported ${value:02X}"


def judge(program: Program, value: int | None, known: dict[str, str],
          excuse: str = "") -> bool:
    """Close the program's check; False when the suite has to fail for it.

    `excuse` is why a failure on this machine says nothing about the firmware.
    """
    reason = known.get(program.key)
    if EXPECT_FAILURE in program.options:
        met, expected = value == FAIL, "it is expected to fail"
    elif EXPECT_NOTHING in program.options:
        met, expected = value is None, "it is expected to report nothing"
    else:
        met, expected = value == PASS, ""
    if met:
        if reason is None or reason.startswith(VARIES):
            check_ok()
            return True
        check_fail(f"as the list expects, but listed as known to fail ({reason}): "
                   f"remove it from {KNOWN_FAILURES.name}")
        return False
    what = outcome(value) + (f"; {expected}" if expected else "")
    if reason is not None:
        check_warn(f"{what}; known: {reason}")
        return True
    if excuse:
        check_warn(f"{what}; {excuse}")
        return True
    check_fail(what)
    return False


def select(listing: str, block: str, pattern: str) -> list[Program]:
    programs = [program for program in parse_list(listing, block)
                if fnmatch.fnmatch(program.label, pattern)
                or fnmatch.fnmatch(program.name, pattern)]
    if not programs:
        raise Failure(f"no program in block {block} matches {pattern!r}")
    return programs


def run_one(api: UltimateApi, program: Program, image: bytes, block: str, register: bool,
            testprogs: Testprogs) -> tuple[int | None, bool]:
    """One program's verdict on this machine, and whether both CIA versions ran."""
    if register:
        return run_program(api, program, image), False
    value = run_on_real_c64(api, program, image, block)
    twin = None if value == PASS else for_new_cias(program, testprogs)
    if twin is not None and run_on_real_c64(api, *twin, block) == PASS:
        detail(f"passes as {twin[0].name}: this C64 has the newer CIAs")
        value = PASS
    return value, twin is not None


def run(args) -> None:
    """Run the suite."""
    if args.write_checksums:
        write_checksums(args.timeout)
        return None
    testprogs = Testprogs(Path(args.testprogs) if args.testprogs else None, args.timeout,
                          parse_checksums(CHECKSUMS.read_text(encoding="utf-8")))
    listing = (HANGMAN_LIST if args.block == "hangman"
               else testprogs.fetch(TEST_LIST).decode("latin-1"))
    programs = select(listing, args.block, args.filter)
    if args.list:
        for program in programs:
            print(program.label, program.cycles, *program.options)
        return None
    known = parse_known(KNOWN_FAILURES.read_text(encoding="utf-8"))

    api = UltimateApi(args.host, args.password or None, args.timeout)
    register = api.machine.debugreg() is not None
    if not register:
        detail("no debug register on this machine: reading border and screen instead")
        known = {}                  # the list is about the Ultimate 64's own C64
    known = known_for(known, args.sid)

    wanted = sorted({program.path for program in programs}
                    | {program.image[1] for program in programs if program.image})
    files = {}
    with check(f"{len(wanted)} programs assembled" if args.block == "hangman" else
               f"{len(wanted)} files of VICE r{REVISION}, fetched where the cache lacks them"):
        for path in wanted:
            try:
                files[path] = testprogs.fetch(path)
            except FileNotFoundError:
                detail(f"not in VICE's repository: {path}")

    failed = []
    if args.sid == "sockets":
        use_socketed_sids(api)
    settings = Settings(api)
    drive = Drive(api)
    try:
        for program in programs:
            check_start(f"{args.block}: {program.label}")
            mount = program.image
            if program.path not in files or (mount and mount[1] not in files):
                check_skip(f"VICE's list names a file that is not in its repository at r{REVISION}")
                continue
            try:
                lacking = settings.prepare(program)
                if lacking is not None:
                    check_skip(f"needs {lacking}, which this machine cannot be set to")
                    continue
                drive.prepare(mount and mount[0], mount and files[mount[1]])
                value, both = run_one(api, program, files[program.path], args.block,
                                      register, testprogs)
                if value != PASS and program.rerun and EXPECT_FAILURE not in program.options:
                    detail(f"{outcome(value)}; the list says to run it again")
                    drive.prepare(mount and mount[0], mount and files[mount[1]])
                    value, both = run_one(api, program, files[program.path], args.block,
                                          register, testprogs)
            except Failure as exc:
                # The device refused something this program needs. That is this
                # program's result; the ones after it may not need it.
                check_fail(format_exception(exc))
                failed.append(program.label)
                continue
            except Exception as exc:
                check_fail(format_exception(exc))
                raise
            # With both CIA versions run, the kind of CIA no longer explains a failure.
            chips = [option for option in program.options
                     if option in CHIP_OPTIONS and not (both and option == CIA_OLD)]
            excuse = "" if register or not chips else (
                f"it is for a C64 with {', '.join(chips)}, which this one may not be")
            met = judge(program, value, known, excuse)
            if shown_last and (not met or excuse):
                for line in shown_last:
                    detail("screen: " + line)
            del shown_last[:]
            if not met:
                failed.append(program.label)
    finally:
        restored = [teardown_step(f"restore {item}",
                                  lambda store=store, item=item, value=value:
                                  api.configs.set(store, item, value))
                    for (store, item), value in settings.found.items()]
        restored += drive.restore()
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
                        help="only programs whose name, or path inside the block, matches, "
                         "for example 'cia*'")
    parser.add_argument("--testprogs", default="", metavar="DIR",
                        help="a local checkout of VICE's testprogs instead of a download")
    parser.add_argument("--sid", choices=("own", "sockets"), default="own",
                        help="the SID the programs meet: the machine's own (default) or "
                             "the chips in its SID sockets")
    parser.add_argument("--list", action="store_true",
                        help="print the selected programs and stop")
    parser.add_argument("--write-checksums", action="store_true",
                        help=f"fetch every file the suite can use and write {CHECKSUMS.name} anew")
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:            # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    if not (args.list or args.write_checksums):
        suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
