#!/usr/bin/env python3
"""Decide what the emulator workflow has to run, from the content of the tree.

    plan.py keys                the cache keys, as name=value lines for $GITHUB_OUTPUT
    plan.py units PASSED...     the units still to run as a JSON list, given those with a stored pass
    plan.py suites UNIT         the suites of one unit, one per line
    plan.py check-deps          after a firmware build: every file the compiler read is in the key

A key is a hash over the git object ids of the files that can change a result, so it
is the same on every branch that holds the same files. What counts is written as what
does NOT: a new directory is part of every key until somebody excludes it here, and a
wrong exclusion is caught by check-deps (firmware) and by tests/lib/emulator_plan_test.py
(tests). See tests/emulator/README.md.
"""

import hashlib
import json
import os
import re
import subprocess
import sys
from dataclasses import dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


@dataclass(frozen=True)
class Unit:
    """Suites that run in one emulator, with the directories under tests/e2e they live in."""

    suites: tuple[str, ...]
    tests: tuple[str, ...]


UNITS = {
    "rest-api": Unit(
        suites=("readmem-mode", "dma-round-trip", "menu-screen", "create-disk-image",
                "rest-api-coverage", "openapi-contract"),
        tests=("api", "lib"),
    ),
    "file-browser": Unit(
        suites=("browser-long-filename", "browser-cbm-names", "cfg-single-group",
                "cfg-unknown-items", "cfg-whitespace"),
        tests=("filemanager", "lib"),
    ),
}

# The directories whose Makefiles build the application the emulator boots.
FIRMWARE_TARGETS = ("target/libs/riscv/lwip", "target/u64ii/riscv/ultimate")

# Not part of the U64-II application. Everything else in the repository is.
NOT_FIRMWARE = re.compile(
    r"(\.github|doc|docker|fpga|python|recovery|tests)/"
    r"|run-tests$"
    r"|[^/]*\.(md|txt)$"
    r"|target/(?!common/|libs/riscv/|u64ii/riscv/ultimate/)"
    r"|software/(wifi|test|nios[^/]*)/"
    r"|software/(.*/)?tests/"
)

# What a test run reads besides the firmware and the tests.
HARNESS = re.compile(r"run-tests$|tools/|doc/api/|tests/(?!e2e/|perf/|soak/)")


def is_firmware(path: str) -> bool:
    return not NOT_FIRMWARE.match(path)


def is_read_by(unit: Unit, path: str) -> bool:
    return bool(HARNESS.match(path)) or any(path.startswith(f"tests/e2e/{name}/") for name in unit.tests)


def tree() -> list[tuple[str, str]]:
    """(path, mode and object id) of every file and submodule of the checked out commit."""
    listing = subprocess.run(["git", "-C", str(ROOT), "ls-tree", "-r", "-z", "HEAD"],
                             check=True, capture_output=True, text=True).stdout
    entries = (line.split("\t", 1) for line in listing.split("\0") if line)
    return [(path, meta) for meta, path in entries]


def digest(entries) -> str:
    return hashlib.sha256("".join(f"{meta}\t{path}\n" for path, meta in entries).encode()).hexdigest()[:20]


def keys(files: list[tuple[str, str]]) -> dict[str, str]:
    """The firmware's key, and one per unit that also holds the firmware's."""
    # This directory pins the compiler, so it belongs to the firmware's key as well.
    firmware = digest(f for f in files if is_firmware(f[0]) or f[0].startswith("tests/emulator/"))
    found = {"firmware": firmware}
    for name, unit in UNITS.items():
        found[name] = f"{firmware}-{digest(f for f in files if is_read_by(unit, f[0]))}"
    return found


def uncovered_dependencies() -> list[str]:
    """Files named in the compiler's .d files that is_firmware() leaves out of the key."""
    wrong = set()
    seen = 0
    for target in FIRMWARE_TARGETS:
        for depfile in (ROOT / target / "output").glob("*.d"):
            for word in depfile.read_text().replace("\\\n", " ").split():
                if word.endswith(":"):
                    continue
                path = os.path.relpath(os.path.normpath(ROOT / target / word), ROOT)
                seen += 1
                if not path.startswith("..") and not is_firmware(path):
                    wrong.add(path)
    if not seen:
        raise SystemExit("check-deps: no .d files, build the firmware first")
    return sorted(wrong)


def main(argv: list[str]) -> int:
    match argv:
        case ["keys"]:
            for name, key in keys(tree()).items():
                print(f"{name}={key}")
        case ["units", *passed]:
            print(json.dumps([name for name in UNITS if name not in passed]))
        case ["suites", name] if name in UNITS:
            print("\n".join(UNITS[name].suites))
        case ["check-deps"]:
            wrong = uncovered_dependencies()
            for path in wrong:
                print(f"check-deps: {path} is compiled in, but NOT_FIRMWARE excludes it", file=sys.stderr)
            return 1 if wrong else 0
        case _:
            print(__doc__, file=sys.stderr)
            return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
