#!/usr/bin/env python3
"""IDEDOS's 1581 speeder against the Software IEC drive in IDE64 Mode, without an IDE64.

IDEDOS (the DOS of the IDE64 cartridge) moves a file with its own code on both sides of
the serial bus. In IDE64 Mode the Software IEC drive answers as a 1581 and its IEC
processor does the drive's side (doc/softiec_ide64_mode.md). The C64 side waits without a
time limit, so a start, a block or an acknowledge that does not come hangs the machine.

iec_ide64_speeder.asm is that C64 side, cycle for cycle at every access to $dd00, with a
watchdog the real one does not have. The suite checks through it:

  - LOAD, byte for byte, at sizes around the 254-byte blocks and with 40 pages, both when
    the C64 is waiting for the first block and when the block is waiting for the C64;
  - a LOAD that is stopped half way, as by the STOP key, and the next one;
  - SAVE at the same sizes, read back over FTP;
  - SAVE to a name that exists: the C64 sees the transfer fail (ST=$80), the drive answers
    63, the file keeps its contents and the next SAVE works, without a reset in between;
  - with IDE64 Mode off the drive does not answer as a 1581, and a speeder started all the
    same ends in the watchdog, with the bus free for the next transfer.

Needs Software IEC with one partition, numbered 1, and a C64 with any KERNAL that keeps
the serial calls of the jump table.
"""
import argparse
import random
import sys
import time
import traceback
import uuid
from dataclasses import dataclass
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                          if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import ftp  # noqa: E402
from api import UltimateApi  # noqa: E402
from assembler import assemble  # noqa: E402
from config_snapshot import Snapshot  # noqa: E402
from iec_agent import OPEN, Agent, iec_drive, restorable_path  # noqa: E402
from report import Failure, check, detail, section, suite_fail, suite_ok, teardown_step  # noqa: E402

SUITE = "ide64_speeder_test"
STORE = "SoftIEC Drive Settings"
DEVICE = 11
BUFFER = 0x2000
LOAD, SAVE = 1, 2
DONE, NOT_1581, STOPPED, REFUSED, NOTHING, HUNG = 0, 1, 2, 3, 4, 0xFF
RESULTS = {DONE: "done", NOT_1581: "the drive does not answer as a 1581", STOPPED: "stopped",
           REFUSED: "a byte was not acknowledged", NOTHING: "nothing to load"}
STAGES = {1: "OPEN", 2: "M-R", 3: "sending the drive code", 4: "waiting for the drive to start",
          5: "the transfer", 6: "CLOSE"}
VECTOR_1581 = b"\x24\xaf\x0d"

# Bytes behind the load address. The drive's first block has 252 of them, the others 254.
SIZES = (1, 252, 253, 506, 507, 3000)
LARGE = 10240
# The pause before the first block, in the program's steps of about 1300 cycles: IDEDOS prints
# its LOADING line there, about 4900 cycles. After the long one the block waits for the C64.
PAUSE_IDEDOS, PAUSE_NONE, PAUSE_LONG = 4, 0, 100

# The drive code is not run by the drive, which only looks in it for the channel, the
# operand of LDX #$60+sa; STX $53. IDEDOS sends 218 bytes for LOAD and 149 for SAVE.
CODE_SIZE = {LOAD: 218, SAVE: 149}
# M-E at $0205, inside the command: get the code's buffer and jump there. The table behind it
# is the one the drive tells LOAD from SAVE by.
ME_START = b"M-E\x05\x02\xa9\x0e\x20\x29\x90\x20\x11\x9f\x69\x03\x48\x98\x48\x60\x00"
TABLES = {LOAD: bytes.fromhex("0f070d050b0309010e060c040a020800"),
          SAVE: bytes.fromhex("8020a040c060e0109030b050d070f000")}

# How long the C64 is left alone: the serial part (up to 280 bytes at the KERNAL's pace, the
# drive's work between them), then about 130 cycles a byte.
SERIAL_SECONDS = 1.0
SECONDS_PER_BYTE = 0.00018
WATCHDOG_STEPS = 60  # of 65536 cycles, about 4 s
WATCHDOG_SECONDS = WATCHDOG_STEPS * 0.0672


@dataclass
class Outcome:
    result: int
    stage: int
    status: int
    end: int
    vector: bytes
    pc: int
    lines: int

    def __str__(self):
        if self.result == HUNG:
            return (f"hung in stage {self.stage} ({STAGES.get(self.stage, '?')}) at ${self.pc:04x}, "
                    f"$dd00 = ${self.lines:02x}")
        return f"{RESULTS.get(self.result, self.result)}, ST=${self.status:02x}"


class Speeder:
    """Drives iec_ide64_speeder.asm through its $c000 mailbox."""

    def __init__(self, api):
        self.api = api
        self.hung = 0

    def start(self):
        self.api.machine.close_menu_from_anywhere()
        self.api.machine.writemem(0xc000, bytes(2))
        self.api.runners.upload(
            "run_prg", assemble(Path(__file__).with_name("iec_ide64_speeder.asm")))
        deadline = time.monotonic() + 15
        while self.api.machine.readmem(0xc001, 1) != b"\xa5":
            if time.monotonic() > deadline:
                raise Failure("the speeder program did not start")
            time.sleep(.05)

    def run(self, operation, name, size, pause=PAUSE_IDEDOS, force=False, stop_pages=0):
        code = bytes([0xA2, 0x60 | (operation == SAVE), 0x86, 0x53]).ljust(CODE_SIZE[operation], b"\xea")
        command = ME_START + TABLES[operation] + b"\x01"
        machine = self.api.machine
        machine.writemem(0xc100, name.encode("ascii"))
        machine.writemem(0xc200, code)
        machine.writemem(0xc300, command)
        machine.writemem(0xc002, bytes([
            operation, DEVICE, pause, WATCHDOG_STEPS, force, stop_pages, len(name),
            BUFFER & 0xFF, BUFFER >> 8, size & 0xFF, size >> 8, len(code), len(command)]))
        machine.writemem(0xc000, b"\x01")
        # Waited blind: a memory read halts the C64 and would stretch the timing under test.
        time.sleep(SERIAL_SECONDS + pause * 0.0013 + size * SECONDS_PER_BYTE)
        state = machine.readmem(0xc000, 0x1b)
        if state[0]:
            time.sleep(WATCHDOG_SECONDS)
            state = machine.readmem(0xc000, 0x1b)
            if state[0]:
                raise Failure(f"the program did not finish, stage {state[0x11]}")
        outcome = Outcome(state[0x10], state[0x11], state[0x12], int.from_bytes(state[0x13:0x15], "little"),
                          state[0x15:0x18], int.from_bytes(state[0x18:0x1a], "little"), state[0x1a])
        self.hung += outcome.result == HUNG
        return outcome


def payload(size, seed):
    """Bytes without a period, so a lost, doubled or swapped byte shows."""
    chooser = random.Random(seed)
    return bytes(chooser.randrange(256) for _ in range(size))


def require(outcome, result, status):
    if (outcome.result, outcome.status) != (result, status):
        raise Failure(f"{outcome}; expected {RESULTS[result]}, ST=${status:02x}")


def require_equal(actual, expected, context):
    if actual != expected:
        first = next((i for i, (a, b) in enumerate(zip(actual, expected)) if a != b),
                     min(len(actual), len(expected)))
        raise Failure(f"{context}: got {len(actual)} bytes, expected {len(expected)}; "
                      f"first difference at {first}")


def require_status(api, code):
    status = iec_drive(api)["last_error"]
    if not status.startswith(f"{code:02d},"):
        raise Failure(f"the drive answers {status!r}, expected {code:02d}")


class Fixture:
    """The directory of this run on the drive's partition, over FTP."""

    def __init__(self, args, directory):
        self.args = args
        self.directory = directory

    def store(self, name, data):
        with ftp.session(self.args.host, self.args.password) as client:
            ftp.store(client, f"{self.directory}/{name}.prg", data)

    def fetch(self, name):
        with ftp.session(self.args.host, self.args.password) as client:
            matches = [n for n in ftp.names(client, self.directory)
                       if n.lower() == f"{name}.prg".lower()]
            if len(matches) != 1:
                raise Failure(f"{len(matches)} files for {name!r}, expected one")
            return ftp.retrieve(client, f"{self.directory}/{matches[0]}")


def check_load(api, speeder, fixture, name, data, pause):
    """LOAD the file, already there, between two guard bytes; compare it with `data`."""
    fixture.store(name, BUFFER.to_bytes(2, "little") + data)
    filler = bytes(b ^ 0xFF for b in data)
    api.machine.writemem(BUFFER, filler + b"\x5a")
    outcome = speeder.run(LOAD, name, len(data), pause)
    require(outcome, DONE, 0x40)
    if outcome.vector != VECTOR_1581:
        raise Failure(f"M-R $FFFC answers {outcome.vector.hex()}, expected {VECTOR_1581.hex()}")
    require_equal(api.machine.readmem(BUFFER, len(data) + 1), data + b"\x5a", name)
    if outcome.end != BUFFER + len(data):
        raise Failure(f"the LOAD ended at ${outcome.end:04x}, expected ${BUFFER + len(data):04x}")


def check_save(api, speeder, fixture, name, data):
    api.machine.writemem(BUFFER, data)
    require(speeder.run(SAVE, name, len(data)), DONE, 0)
    require_equal(fixture.fetch(name), BUFFER.to_bytes(2, "little") + data, name)
    require_status(api, 0)


def run(args):
    api = UltimateApi(args.host, args.password, args.timeout)
    agent = Agent(api)
    drives = {name: value for entry in api.rest.json("/v1/drives")["drives"]
              for name, value in entry.items()}
    if any(name != "IEC Drive" and d.get("enabled") and d.get("bus_id") == DEVICE
           for name, d in drives.items()):
        raise Failure(f"Device {DEVICE} is already in use")
    partitions = drives["IEC Drive"]["partitions"]
    if len(partitions) != 1 or partitions[0]["id"] != 1:
        raise Failure("This test requires one Software IEC partition, numbered 1")
    original_path = partitions[0]["path"]
    saved = Snapshot(args.host, {STORE: api.configs.category(STORE)})
    folder = "id" + uuid.uuid4().hex[:8]
    root = None
    directory = None
    started = False
    speeder = Speeder(api)
    try:
        api.configs.set(STORE, "Soft Drive Bus ID", DEVICE)
        api.configs.set(STORE, "IEC Drive", "Enabled")
        api.configs.set(STORE, "IDE64 Mode", "Enabled")
        agent.start()
        started = True
        agent.call(OPEN, channel=15)
        agent.command("UI", allowed=(73,))
        agent.command("CD//")
        root = iec_drive(api)["partitions"][0]["path"]
        original_path = restorable_path(api, original_path, root)
        directory = f"{root.rstrip('/')}/{folder}"
        with ftp.session(args.host, args.password) as client:
            client.mkd(directory)
        agent.command("CD//" + folder.upper())
        fixture = Fixture(args, directory)
        speeder.start()
        failed = []

        def attempt(label, action):
            try:
                with check(label):
                    action()
            except Failure:
                failed.append(label)

        section("LOAD")
        for size in (*SIZES, LARGE):
            attempt(f"load {size} bytes",
                    lambda size=size: check_load(api, speeder, fixture, f"L{size}",
                                                 payload(size, size), PAUSE_IDEDOS))
        attempt("load 3000 bytes, the C64 asks for the first block at once",
                lambda: check_load(api, speeder, fixture, "LP0", payload(3000, 1), PAUSE_NONE))
        attempt("load 3000 bytes, the first block waits for the C64",
                lambda: check_load(api, speeder, fixture, "LP1", payload(3000, 2), PAUSE_LONG))

        def stopped():
            data = payload(3000, 3)
            fixture.store("LS", BUFFER.to_bytes(2, "little") + data)
            api.machine.writemem(BUFFER, bytes(3000))
            require(speeder.run(LOAD, "LS", len(data), stop_pages=4), STOPPED, 0)
            require_equal(api.machine.readmem(BUFFER, 3000), data[:1024] + bytes(3000 - 1024), "LS")
            check_load(api, speeder, fixture, "LS2", payload(507, 4), PAUSE_IDEDOS)
        attempt("a load stopped after 1024 bytes, and the next load", stopped)

        section("SAVE")
        for size in (*SIZES, LARGE):
            attempt(f"save {size} bytes",
                    lambda size=size: check_save(api, speeder, fixture, f"S{size}",
                                                 payload(size, size + 1)))

        def exists():
            old = BUFFER.to_bytes(2, "little") + payload(600, 10)
            new = payload(700, 11)
            fixture.store("EXISTS", old)
            api.machine.writemem(BUFFER, new)
            require(speeder.run(SAVE, "EXISTS", len(new)), REFUSED, 0x80)
            require_status(api, 63)
            require_equal(fixture.fetch("EXISTS"), old, "the file that was there")
            check_save(api, speeder, fixture, "AFTER63", new)
        attempt("save to a name that exists: 63, the file unchanged, and the next save", exists)

        section("no speeder")
        before = speeder.hung

        def mode_off():
            api.configs.set(STORE, "IDE64 Mode", "Disabled")
            try:
                outcome = speeder.run(LOAD, "L507", 507)
                require(outcome, NOT_1581, 0)
                hang = speeder.run(LOAD, "L507", 507, force=True)
                if (hang.result, hang.stage) != (HUNG, 4):
                    raise Failure(f"a start that cannot come: {hang}")
                detail(f"forced start: {hang}")
            finally:
                api.configs.set(STORE, "IDE64 Mode", "Enabled")
            check_load(api, speeder, fixture, "AFTEROFF", payload(507, 12), PAUSE_IDEDOS)
        attempt("IDE64 Mode off: no 1581; a start that never comes ends in the watchdog; "
                "the next load", mode_off)
        if before:
            detail(f"{before} transfers hung and were ended by the watchdog")
        if failed:
            raise Failure(f"{len(failed)} checks failed: {'; '.join(failed)}")
        return True
    finally:
        def restore_iec():
            if started:
                agent.start()
                agent.call(OPEN, channel=15)
                agent.command("UI", allowed=(73,))
                if root is not None:
                    agent.command("CD//" + original_path[len(root):].upper())

        def restore_config():
            _, refused = saved.restore(api)
            if refused:
                raise Failure(f"Settings restoration refused: {refused}")

        def remove_fixtures():
            if directory is None:
                return
            with ftp.session(args.host, args.password) as client:
                for name in ftp.names(client, directory):
                    client.delete(f"{directory}/{name}")
                client.rmd(directory)
        cleanup_ok = True
        for label, action in (("restore IEC working directory", restore_iec),
                              ("restore drive settings", restore_config),
                              ("remove only this run's fixtures", remove_fixtures),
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
