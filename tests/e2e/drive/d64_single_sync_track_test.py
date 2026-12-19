#!/usr/bin/env python3
"""E2E: a track with one sync mark and no sector, written to a D64, must not hang the drive.

A program that measures the speed of a 1541 writes a reference track: all $FF,
then a few other bytes. So does `rpm3.prg` of VICE's testbench. The track holds
exactly one sync mark and nothing a sector could be decoded from.

When the disk is a D64, the firmware decodes every track the drive has written
back into sectors. `GcrImage::convert_gcr_track_to_bin()` looked for the next
sync mark, found the same one again, and never noticed that it had gone round
the track: it compared the new position with the old one for "before", and the
two were equal. The loop did not end. It runs in the drive's task under the
drive's lock, so from then on every command to that drive answered
`423 Could not obtain lock of subsystem`, the menu button did nothing, and only
a cold boot helped (#1217).

  control   a blank D64 is mounted in an emulated 1541 and the drive answers a
            command.
  the track the C64 sends the drive a routine with M-W, starts it with M-E, and
            the routine writes the track the head is on: 8192 times $FF, then
            five $5A. Afterwards the drive answers the C64 on its error channel.
  the drive the firmware has had time to write the track back, and the drive
            still takes commands: it gives up the disk and takes another.
            Master answers 423 here.

Mounts its own image read/write in /Temp, discards the changes and deletes it,
and puts the drive back to the model and power state it had.
"""

import argparse
import posixpath
import sys
import time
from pathlib import Path

SCRIPT_DIR = Path(__file__).resolve().parent

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import ftp as ftp_lib  # noqa: E402
from api import UltimateApi  # noqa: E402
from assembler import assemble  # noqa: E402
from report import (  # noqa: E402
    Failure,
    check,
    detail,
    format_exception,
    suite_fail,
    suite_ok,
)

SUITE = "d64_single_sync_track_test"
SOURCE = SCRIPT_DIR / "single_sync_track.asm"
IMAGE_PATH = "/Temp/d64-single-sync-track.d64"
SECOND_IMAGE_PATH = "/Temp/d64-single-sync-track-2.d64"

# 683 sectors of 256 bytes, tracks 1 to 35. The drive is never asked to read
# the disk, so it does not have to be formatted.
D64_BYTES = 683 * 256

RESULT_STATUS = 0xc000
RESULT_BYTES = 3
RESULT_DATA = 0xc100
MESSAGE_BYTES = 64
STATUS_DONE = 0x01
READY_MARK = 0xa5
PROGRAM_TIMEOUT_SECONDS = 30.0
POLL_SECONDS = 0.5
# The firmware writes a track back once the drive has stopped writing to it.
# On master the drive was locked by the time this had passed.
WRITE_BACK_SECONDS = 5.0
LIVENESS_TIMEOUT_SECONDS = 20.0


class SuiteRunner:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.api = UltimateApi(args.host, args.password or None, args.timeout)
        self.slot = ""
        self.bus_id = 0
        self.drive_before = None

    def store(self, path: str) -> None:
        with ftp_lib.session(self.args.host, self.args.password or None) as client:
            ftp_lib.store(client, path, bytes(D64_BYTES))

    def prepare(self) -> None:
        drives = self.api.drives.list()
        self.slot = "b" if "b" in drives else "a"
        if self.slot not in drives:
            raise Failure("the device exposes neither drive a nor drive b")
        if drives[self.slot].bus_id is None:
            raise Failure(f"drive {self.slot} has no IEC bus ID")
        self.bus_id = drives[self.slot].bus_id
        self.drive_before = drives[self.slot]
        self.api.drives.set_mode(self.slot, "1541")
        self.api.drives.on(self.slot)
        self.store(IMAGE_PATH)
        self.api.drives.mount(self.slot, IMAGE_PATH, type="d64", mode="readwrite")
        mounted = self.api.drives.get(self.slot)
        if posixpath.basename(IMAGE_PATH) not in mounted.image_file:
            raise Failure(f"drive reports {mounted.image_file!r}, expected {IMAGE_PATH!r}")
        self.api.drives.reset(self.slot)

    def write_track(self) -> str:
        """Run the program and return what the drive says on its error channel afterwards."""
        prg = assemble(SOURCE, {"DEVICE": self.bus_id})
        self.api.machine.writemem(RESULT_STATUS, bytes(RESULT_BYTES), idempotent=True)
        self.api.machine.writemem(RESULT_DATA, bytes(MESSAGE_BYTES), idempotent=True)
        status, _, body = self.api.runners.upload("run_prg", prg)
        if status != 200:
            raise Failure(f"run_prg returned HTTP {status}: {body[:160]!r}")
        deadline = time.monotonic() + PROGRAM_TIMEOUT_SECONDS
        while True:
            result = self.api.machine.readmem(RESULT_STATUS, RESULT_BYTES)
            if result[1] == READY_MARK and result[0] != 0:
                break
            if time.monotonic() >= deadline:
                raise Failure(f"the program did not finish: result={result.hex(' ')}")
            time.sleep(POLL_SECONDS)
        if result[0] != STATUS_DONE:
            raise Failure(f"the program failed on the bus: result={result.hex(' ')}")
        message = self.api.machine.readmem(RESULT_DATA, MESSAGE_BYTES).split(b"\r")[0]
        answer = message.decode("ascii", "replace")
        detail(f"the drive answers the C64: {answer}")
        return answer

    def run(self) -> None:
        with check("[control] the drive takes a blank D64 and a command"):
            self.prepare()

        with check("the drive writes a track of $FF and five $5A"):
            answer = self.write_track()
            if not answer.startswith("00,"):
                raise Failure(f"the drive answered {answer!r}")

        with check("[wrong on master] the drive still takes commands afterwards"):
            time.sleep(WRITE_BACK_SECONDS)
            self.api.drives.unlink(self.slot)
            self.api.drives.remove(self.slot)
            self.store(SECOND_IMAGE_PATH)
            self.api.drives.mount(self.slot, SECOND_IMAGE_PATH, type="d64", mode="readwrite")
            mounted = self.api.drives.get(self.slot)
            if posixpath.basename(SECOND_IMAGE_PATH) not in mounted.image_file:
                raise Failure(f"drive reports {mounted.image_file!r} after the second mount")
            reason = self.api.unreachable_reason(LIVENESS_TIMEOUT_SECONDS)
            if reason:
                raise Failure(reason)

    def cleanup(self) -> None:
        # The track left the disk modified, and a modified disk is not removed
        # until it is saved. Unlinking it first gives up the changes, which
        # belong to this suite's own image.
        try:
            if self.slot:
                self.api.drives.unlink(self.slot)
                self.api.drives.remove(self.slot)
        except Exception:
            pass
        # The drive goes back to the model and power state it had.
        try:
            if self.drive_before is not None:
                self.api.drives.set_mode(self.slot, self.drive_before.type)
                if not self.drive_before.enabled:
                    self.api.drives.off(self.slot)
        except Exception:
            pass
        try:
            with ftp_lib.session(self.args.host, self.args.password or None) as client:
                ftp_lib.delete_quietly(client, IMAGE_PATH)
                ftp_lib.delete_quietly(client, SECOND_IMAGE_PATH)
        except Exception:
            pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    cli.add_device_arguments(parser, timeout=15.0, colour=False)
    args = parser.parse_args()
    runner = SuiteRunner(args)
    try:
        runner.run()
    except Failure as failure:
        suite_fail(SUITE, str(failure))
        return 1
    except Exception as exc:  # noqa: BLE001 - the harness reports, it does not raise
        suite_fail(SUITE, format_exception(exc))
        return 1
    finally:
        runner.cleanup()
    return suite_ok(SUITE)


if __name__ == "__main__":
    sys.exit(main())
