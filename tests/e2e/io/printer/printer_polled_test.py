#!/usr/bin/env python3
# E2E: printing from the C64 must survive a host that reads C64 memory over REST (issue #1120).

"""Regression test for upstream issue #1120: a REST memory read halts the 6510 while the IEC
processor keeps running, and a C64 that prints (PRINT#, CHKOUT, CHROUT, CLRCHN) then stops for good
in the KERNAL, with interrupts off, waiting for an acknowledge it missed.

It runs the print loop of c64bridge: printer_polled_e2e.prg prints the number of every pass as four
hex digits to the virtual printer (ASCII output) while the host reads 4096 bytes of C64 memory every
30 ms, from before the first pass. The test passes when

1. the pass counter never stands still for STALL_SECONDS (no hang),
2. no pass ended with a KERNAL error or ST <> 0 (error reports),
3. the printed file starts with the line 0000 (the printer is switched off and on first, so no bytes of an
   earlier job are left in its buffer) and has no pass number missing or twice and no damaged line (the
   last line of the file may be cut by the job's end); a failing file is saved and its path printed,
4. READS reads were made within CEILING_SECONDS and at least MIN_PASSES passes finished.

Without the fix the loop stops after 65 to 90 reads on a C64 Ultimate and an Ultimate 64 Elite and the
test fails. Settings are set over REST (RAM only) and restored; the output directory is removed.
"""

import argparse
import itertools
import re
import sys
import tempfile
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import ftp as ftp_lib  # noqa: E402  (needs tests/lib on sys.path first)
import targets  # noqa: E402  (needs tests/lib on sys.path first)
from report import (  # noqa: E402  (needs tests/lib on sys.path first)
    Failure, check_fail, check_ok, check_skip, check_start, detail, section, suite_fail, suite_ok, suite_skip)

sys.path.insert(0, bootstrap.directory("e2e", "io", "printer"))
import printer_test  # noqa: E402  (local module: the client and the FTP helpers)

PRG_PATH = str(Path(__file__).resolve().parent / "printer_polled_e2e.prg")
PASSES_ADDR, ERRORS_ADDR, RUNNING_ADDR = 0xCF00, 0xCF02, 0xCF04
POLL_ADDR, POLL_LENGTH, POLL_SECONDS = 0x0400, 4096, 0.03
STALL_SECONDS = 4.0
QUICK_SECONDS = 1.0
# Each pass makes two REST calls (the 4 KB read, about 150 ms, and a 4-byte counter read) and sleeps
# 30 ms, so a correct build manages about 290 passes in 60 s (the loop prints about 70 passes a second
# meanwhile); without the fix the loop stops after 65 to 90 reads. The ceiling is loose: slow replies
# must not fail the run, only a C64 that stops advancing or too few reads.
READS = 200
CEILING_SECONDS = 300.0
MIN_PASSES = 500
SETTLE_SECONDS = 8.0

PRINTER = "Printer Settings"
SETTINGS = ("IEC printer", "Bus ID", "Emulation", "Output file", "Output type")


def read_file(inspector, path):
    try:
        return inspector.download(path)
    except (OSError, Failure):
        return None


def settled_file(args, inspector, path):
    """The printer spool drains after the C64 is reset: read the file when its size stops changing."""
    last, since, deadline = None, time.monotonic(), time.monotonic() + 90.0
    while time.monotonic() < deadline:
        data = read_file(inspector, path)
        size = None if data is None else len(data)
        if size != last:
            last, since = size, time.monotonic()
        if time.monotonic() - since >= SETTLE_SECONDS:
            return data
        time.sleep(2.0)
    return read_file(inspector, path)


def judge_numbers(data):
    """(lost, repeated, damaged, count, head, first_bad) among the pass numbers in `data`.

    Judging starts at the first line that reads 0000, the first pass; `head` is the number of bytes
    before it (0 when the file starts there, the whole file when no line reads 0000). The last line is
    not judged, the job's end may cut it. `first_bad` is (line index, byte offset) of the first line
    that is damaged or out of sequence, or None; the index counts the non-empty lines of the file.
    """
    kept = [i for i, byte in enumerate(data) if byte != 0x0A]
    text = bytes(data[i] for i in kept)
    lines = [(match.group(), kept[match.start()]) for match in re.finditer(rb"[^\r]+", text)]
    start = next((n for n, (line, _) in enumerate(lines) if line == b"0000"), None)
    if start is None:
        return 0, 0, 0, 0, len(data), None
    head = lines[start][1]
    numbers, damaged, first_bad = [], 0, None
    for n, (line, offset) in enumerate(lines[start:-1], start):
        if re.fullmatch(rb"[0-9A-Fa-f]{4}", line):
            numbers.append((int(line, 16), n, offset))
        else:
            damaged += 1
            first_bad = first_bad or (n, offset)
    lost = repeated = 0
    for (before, _, _), (after, n, offset) in itertools.pairwise(numbers):
        step = (after - before) & 0xFFFF
        if step == 0 or step >= 0x8000:
            repeated += 1
        elif step > 1:
            lost += step - 1
        else:
            continue
        if first_bad is None or n < first_bad[0]:
            first_bad = (n, offset)
    return lost, repeated, damaged, len(numbers), head, first_bad


def prepare(client, base):
    # Bytes the printer still holds from an earlier job (up to 255, written only when its buffer fills)
    # would end up at the head of this job's file; only switching the printer off drops them.
    client.set_config(PRINTER, "IEC printer", "Disabled")
    client.set_config(PRINTER, "IEC printer", "Enabled")
    client.set_config(PRINTER, "Output file", base + "old")
    client.set_config(PRINTER, "Output type", "RAW")
    client.set_config(PRINTER, "Output type", "ASCII")
    time.sleep(5.0)
    for item, value in (("IEC printer", "Enabled"), ("Bus ID", "4"), ("Emulation", "Commodore MPS"),
                        ("Output file", base), ("Output type", "ASCII")):
        client.set_config(PRINTER, item, value)


def start_program(client):
    client.close_menu_from_anywhere()
    client.api.machine.reset(force=True)
    client.writemem(PASSES_ADDR, bytes(16))
    client.run_prg(printer_test.load_prg(PRG_PATH))


def print_loop(client, args, inspector, directory):
    base = f"{directory}/loop"
    printer_test.require_output_file_length(base)
    prepare(client, base)
    start_program(client)
    began = time.monotonic()
    reads, last, passes, errors = 0, None, 0, 0
    # A stall is the counter standing still across passes whose requests all came back quickly: time
    # spent inside a slow request is not counted, and a slow request starts the count again.
    stalled, mark = 0.0, began
    hung = False
    while reads < READS and time.monotonic() - began < CEILING_SECONDS:
        first = time.monotonic()
        client.readmem(POLL_ADDR, POLL_LENGTH)
        reads += 1
        second = time.monotonic()
        counters = client.readmem(PASSES_ADDR, 4)
        now = time.monotonic()
        passes = counters[0] | counters[1] << 8
        errors = counters[2] | counters[3] << 8
        quick = second - first < QUICK_SECONDS and now - second < QUICK_SECONDS
        if passes != last or not quick:
            last, stalled = passes, 0.0
        else:
            stalled += now - mark
        mark = now
        if stalled >= STALL_SECONDS:
            hung = True
            break
        time.sleep(POLL_SECONDS)
    client.api.machine.reset(force=True)
    data = settled_file(args, inspector, f"{base}.txt")
    failures = []
    check_start("the C64 did not hang")
    if hung:
        check_fail(f"the print loop stopped advancing: the pass counter stood at {passes} "
                   f"for {STALL_SECONDS:.0f} s after {reads} reads")
        failures.append(f"print loop stopped advancing after {reads} reads")
    else:
        check_ok(f"{passes} passes, {reads} reads")
    check_start("enough reads and passes to mean something")
    if hung:
        check_skip("the loop hung, see above")
    elif reads >= READS and passes >= MIN_PASSES:
        check_ok()
    else:
        check_fail(f"{reads} reads (need {READS} within {CEILING_SECONDS:.0f} s), {passes} passes (need {MIN_PASSES})")
        failures.append("too few reads or passes")
    check_start("no pass ended with an error")
    if errors == 0:
        check_ok()
    else:
        check_fail(f"{errors} of {passes} passes")
        failures.append(f"{errors} error reports")
    check_start("printed pass numbers: none lost, none repeated, none damaged")
    if data is None and hung:
        check_skip("no printer file: the loop stopped before the printer wrote one")
    elif data is None:
        check_fail("no printer file")
        failures.append("no printer file")
    else:
        lost, repeated, damaged, count, head, first_bad = judge_numbers(data)
        if lost == repeated == damaged == head == 0 and count:
            check_ok(f"{count} lines")
        else:
            with tempfile.NamedTemporaryFile(prefix="printer_polled_", suffix=".txt", delete=False) as saved:
                saved.write(data)
            where = "" if first_bad is None else f", first bad line {first_bad[0]} at byte {first_bad[1]}"
            check_fail(f"{count} lines, head: {head} bytes before the first line 0000, lost {lost}, "
                       f"repeated {repeated}, damaged {damaged}{where}; printed file saved as {saved.name}")
            failures.append(f"printed output: head {head} bytes, lost {lost}, repeated {repeated}, "
                            f"damaged {damaged}{where}")
    return failures


def main():
    parser = argparse.ArgumentParser(description="Printing while the host reads C64 memory (issue #1120).")
    cli.add_device_arguments(parser, colour=False, timeout=None)
    parser.add_argument("--ftp-user", default=printer_test.FTP_USER_DEFAULT)
    parser.add_argument("--ftp-password", default=printer_test.FTP_DEFAULT_PASSWORD)
    args = parser.parse_args()
    if targets.is_cartridge(args.host):
        suite_skip("printer_polled_test", "a cartridge's printer is not the one under test here")
        return 0
    client = printer_test.U64Client(args.host, args.password, timeout=30)
    check_start(f"REST reachable at {args.host}")
    if not client.is_alive():
        check_fail("no response from /v1/version")
        return 1
    check_ok()
    inspector = printer_test.FtpInspector(args.host, args.ftp_user, args.ftp_password)
    directory = f"{inspector.printer_root()}/printer/p{int(time.time()) % 0xFFFF:04x}"
    inspector.ensure_directory(directory)
    snapshot = {item: client.get_config(PRINTER, item) for item in SETTINGS}
    failures = []
    try:
        section("print loop with a 4 KB read every 30 ms")
        failures += print_loop(client, args, inspector, directory)
    finally:
        section("restoring original settings")
        for step in (lambda: client.api.machine.reset(force=True),
                     lambda: client.set_config(PRINTER, "Output file", f"{directory}/old"),
                     lambda: client.set_config(PRINTER, "Output type", "RAW")):
            try:
                step()
            except Exception as exc:  # noqa: BLE001 - restoring must not stop at the first failure
                detail(f"could not quiesce the printer: {exc}")
        time.sleep(5.0)
        for item, value in snapshot.items():
            try:
                client.set_config(PRINTER, item, value)
            except Exception as exc:  # noqa: BLE001
                failures.append(f"could not restore {item}: {exc}")
        try:
            with ftp_lib.session(args.host, args.ftp_password, 15, user=args.ftp_user) as ftp:
                ftp_lib.remove_tree(ftp, directory)
        except Exception as exc:  # noqa: BLE001
            detail(f"could not clean up {directory}: {exc}")
    section("summary")
    if failures:
        suite_fail("printer_polled_test", "; ".join(failures))
        return 1
    suite_ok("printer_polled_test", "the C64 kept printing and every line arrived")
    return 0


if __name__ == "__main__":
    sys.exit(main())
