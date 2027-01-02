#!/usr/bin/env python3
# Gate check: the emulator workflow reruns what a change can affect, and only that.

"""Check the cache keys of tests/emulator/plan.py against the tree, no device.

The emulator workflow skips a unit of suites when the same content passed before.
A file that can change a result but is not in the unit's key would hand back an old
pass for new code, and nothing would show it. So this checks that

1. a unit's key holds every test module its suites import, followed through the tree;
2. a change reaches the keys it has to, and a change to another product reaches none;
3. every unit names registered device suites, and the workflow looks each unit up.

What the firmware is compiled from is checked where it is compiled: `plan.py check-deps`
in .github/workflows/emulator.yml.
"""

import ast
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
from registry_test import load_runner  # noqa: E402
from report import Failure, check, detail, suite_fail, suite_ok  # noqa: E402

sys.path.insert(0, bootstrap.directory("emulator"))
import plan  # noqa: E402

NAME = "emulator_plan_test"
TESTS = plan.ROOT / "tests"
WORKFLOW = plan.ROOT / ".github" / "workflows" / "emulator.yml"

# A path and the keys a change to it must alter. The paths need not exist.
CHANGES = {
    "software/api/route_machine.cc": {"firmware", "rest-api", "file-browser"},
    "software/lwip": {"firmware", "rest-api", "file-browser"},
    "software/a_new_directory/file.cc": {"firmware", "rest-api", "file-browser"},
    "roms/1541.bin": {"firmware", "rest-api", "file-browser"},
    "target/common/rules.mk": {"firmware", "rest-api", "file-browser"},
    "target/u64ii/riscv/ultimate/Makefile": {"firmware", "rest-api", "file-browser"},
    "tests/emulator/downloads.sha256": {"firmware", "rest-api", "file-browser"},
    "tests/lib/rest.py": {"rest-api", "file-browser"},
    "tests/e2e/lib/ui_backend.py": {"rest-api", "file-browser"},
    "run-tests": {"rest-api", "file-browser"},
    "tests/e2e/api/menu_screen_test.py": {"rest-api"},
    "tests/e2e/filemanager/cfg_fixture.py": {"file-browser"},
    "tests/e2e/io/iec/rel_copy_test.py": set(),
    "tests/soak/api/heap_leak_test.py": set(),
    "target/u64/nios2/ultimate/Makefile": set(),
    "target/u2plus_L/riscv/ultimate/Makefile": set(),
    "fpga/io/usb/usb_host.vhd": set(),
    "software/wifi/raw_c3/main/main.c": set(),
    "software/filemanager/tests/Makefile": set(),
    "doc/machine_code_monitor.md": set(),
    "README.txt": set(),
}


def imported_files(suite: str) -> set[Path]:
    """Every module under tests/ that the suite loads, itself included."""
    found: set[Path] = set()
    queue = [plan.ROOT / suite]
    while queue:
        path = queue.pop()
        if path in found:
            continue
        found.add(path)
        folders = [path.parent, TESTS / "lib", TESTS / "e2e" / "lib"]
        names = set()
        for node in ast.walk(ast.parse(path.read_text(encoding="utf-8"))):
            if isinstance(node, ast.Import):
                names.update(alias.name for alias in node.names)
            elif isinstance(node, ast.ImportFrom) and node.module:
                names.add(node.module)
                names.update(f"{node.module}.{alias.name}" for alias in node.names)
            elif isinstance(node, ast.Call) and ast.unparse(node.func) == "bootstrap.directory":
                folders.append(TESTS.joinpath(*(ast.literal_eval(arg) for arg in node.args)))
        for name in names:
            for folder in folders:
                base = folder.joinpath(*name.split("."))
                for candidate in (base.with_suffix(".py"), base / "__init__.py"):
                    if candidate.is_file():
                        queue.append(candidate)
    return found


def run_checks() -> None:
    registered = {suite.name: suite for suite in load_runner().SUITES}
    workflow = WORKFLOW.read_text(encoding="utf-8")

    for name, unit in plan.UNITS.items():
        with check(f"{name}: its suites are registered and its key holds what they import"):
            files = set()
            for suite in unit.suites:
                if suite not in registered or not registered[suite].needs_device:
                    raise Failure(f"{suite} is not a device suite in run-tests")
                files |= imported_files(registered[suite].path)
            paths = {str(path.relative_to(plan.ROOT)) for path in files}
            missing = sorted(path for path in paths if not plan.is_read_by(unit, path))
            if missing:
                raise Failure(f"not in the key: {', '.join(missing)}")
            detail(f"{len(unit.suites)} suites, {len(paths)} modules")

        with check(f"{name}: the workflow looks it up under its own key"):
            for text in (f"key: emulator-pass-{name}-${{{{ steps.keys.outputs.{name} }}}}",
                         f"{name}: ${{{{ steps.keys.outputs.{name} }}}}",
                         f"steps.{name}.outputs.cache-hit == 'true' && '{name}'"):
                if text not in workflow:
                    raise Failure(f"emulator.yml has no {text!r}")

    with check("a change reaches the keys it can affect, and no other"):
        files = plan.tree()
        before = plan.keys(files)
        for path, expected in CHANGES.items():
            after = plan.keys([entry for entry in files if entry[0] != path] + [(path, "changed")])
            changed = {name for name in before if before[name] != after[name]}
            if changed != expected:
                raise Failure(f"{path} changes {sorted(changed)}, expected {sorted(expected)}")
        detail(f"{len(CHANGES)} changes")


def main() -> int:
    try:
        run_checks()
    except Failure as exc:
        suite_fail(NAME, str(exc))
        return 1
    suite_ok(NAME)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
