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

Taking "the same position" for once round as well ends that track, and leaves a
second one that does not end: one sync mark with a header behind it that lies
across the end of the buffer the track is kept in, and no data block. Behind
the header the decoder goes on from the beginning of the buffer, so the mark it
finds next, the same one, lies behind the position it came from and looks like
progress.

  control   a blank D64 is mounted in an emulated 1541 and the drive answers a
            command.
  the track the C64 sends the drive a routine with M-W, starts it with M-E, and
            the routine writes the track the head is on: 8192 times $FF, then
            five $5A. Afterwards the drive answers the C64 on its error channel.
  the drive the firmware has had time to write the track back, and the drive
            still takes commands: it gives up the disk and takes another.
            Master answers 423 here.
  the header on that other disk the routine writes track 18 as gap bytes, with
            one sync mark and the header of sector 0 across the end of the
            buffer, and the drive gives up this disk as well.

Takes a drive that holds no disk, drive b before drive a, and is skipped when
both hold one: a disk somebody has mounted may carry changes that are not
saved. Mounts its own images read/write in /Temp, discards the changes and
deletes them, and puts the drive back to the model and power state it had. It
unlinks and removes a disk only while the drive reports the image this suite
mounted there.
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
    suite_skip,
)

SUITE = "d64_single_sync_track_test"
SOURCE = SCRIPT_DIR / "single_sync_track.asm"
IMAGE_PATH = "/Temp/d64-single-sync-track.d64"
SECOND_IMAGE_PATH = "/Temp/d64-single-sync-track-2.d64"
THIRD_IMAGE_PATH = "/Temp/d64-single-sync-track-3.d64"
IMAGE_PATHS = (IMAGE_PATH, SECOND_IMAGE_PATH, THIRD_IMAGE_PATH)

# 683 sectors of 256 bytes, tracks 1 to 35. The drive is never asked to read
# the disk, so it does not have to be formatted.
D64_BYTES = 683 * 256

# Where the firmware puts track 18 of a D64, as GcrImage::convert_track_bin2gcr()
# does it: 7142 bytes, sector 0 first, and the whole turned round by the drive's
# "Track Twist", which counts in hundreds of bytes and shrinks by a sixteenth
# in the second speed zone.
TRACK = 18
TRACK_BYTES = 0x1BE6
TWIST_SIXTEENTHS = 15
SYNC_BYTES = 5
HEADER_BYTES = 10
# How much of the header lies in front of the end of the buffer.
HEADER_BYTES_BEFORE_END = 5
# The routine has read sync mark and header of sector 0 and then turns the head
# to writing. Its first byte lands three bytes behind the header: measured on a
# G64, which the firmware stores as written. Four bytes either way still leave
# the header across the end.
FIRST_WRITTEN_AFTER_SECTOR_0 = SYNC_BYTES + HEADER_BYTES + 3
# Gap bytes beyond one revolution, so that none of the old track is left.
OVERLAP_BYTES = 32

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


class Skip(Exception):
    """The suite cannot run on this machine as it stands."""


class SuiteRunner:
    def __init__(self, args: argparse.Namespace) -> None:
        self.args = args
        self.api = UltimateApi(args.host, args.password or None, args.timeout)
        self.slot = ""
        self.bus_id = 0
        self.drive_before = None
        # The image this suite has mounted, once the drive has reported it.
        self.own_image = ""

    def store(self, path: str) -> None:
        with ftp_lib.session(self.args.host, self.args.password or None) as client:
            ftp_lib.store(client, path, bytes(D64_BYTES))

    def choose_drive(self) -> None:
        """Take a drive that holds no disk, so that nobody's disk is given up."""
        drives = self.api.drives.list()
        usable = [drives[slot] for slot in ("b", "a")
                  if slot in drives and drives[slot].bus_id is not None]
        if not usable:
            raise Failure("the device exposes neither drive a nor drive b with an IEC bus ID")
        empty = [drive for drive in usable if not drive.mounted]
        if not empty:
            held = ", ".join(f"drive {drive.slot} holds {drive.image_file!r}"
                             for drive in sorted(usable, key=lambda drive: drive.slot))
            raise Skip(f"no drive without a disk: {held}")
        self.slot = empty[0].slot
        self.bus_id = empty[0].bus_id
        self.drive_before = empty[0]

    def mount(self, path: str) -> None:
        """Store a blank D64 at `path` and mount it; from then on the disk is this suite's."""
        self.store(path)
        self.api.drives.mount(self.slot, path, type="d64", mode="readwrite")
        mounted = self.api.drives.get(self.slot)
        if posixpath.basename(path) not in mounted.image_file:
            raise Failure(f"drive reports {mounted.image_file!r}, expected {path!r}")
        self.own_image = path

    def give_up_disk(self) -> None:
        """Unlink and remove the disk in the drive, when it is the one this suite mounted.

        The track left the disk modified, and a modified disk is not removed
        until it is saved. Unlinking it first gives up the changes.
        """
        if not self.own_image:
            return
        reported = self.api.drives.get(self.slot).image_file
        if posixpath.basename(self.own_image) not in reported:
            self.own_image = ""
            raise Failure(f"drive {self.slot} reports {reported!r}, which this suite did not "
                          f"mount; left as it is")
        self.api.drives.unlink(self.slot)
        self.api.drives.remove(self.slot)
        self.own_image = ""

    def prepare(self) -> None:
        self.api.drives.set_mode(self.slot, "1541")
        self.api.drives.on(self.slot)
        self.mount(IMAGE_PATH)
        self.api.drives.reset(self.slot)

    def lone_header_counts(self) -> tuple[int, int]:
        """How many gap bytes the routine writes in front of the sync mark and behind the header."""
        twist = int(self.api.configs.get(f"Drive {self.slot.upper()} Settings", "Track Twist"))
        sector_0 = (TRACK * (twist * 100 * TWIST_SIXTEENTHS // 16)) % TRACK_BYTES
        first_written = sector_0 + FIRST_WRITTEN_AFTER_SECTOR_0
        sync_at = TRACK_BYTES - HEADER_BYTES_BEFORE_END - SYNC_BYTES
        lead = (sync_at - first_written) % TRACK_BYTES or TRACK_BYTES
        trail = TRACK_BYTES + OVERLAP_BYTES - lead - SYNC_BYTES - HEADER_BYTES
        detail(f"Track Twist {twist}: sector 0 at {sector_0}, {lead} gap bytes, mark and "
               f"header, {trail} gap bytes")
        return lead, trail

    def write_track(self, lone_header: bool) -> str:
        """Run the program and return what the drive says on its error channel afterwards."""
        lead, trail = self.lone_header_counts() if lone_header else (1, 1)
        defines = {"DEVICE": self.bus_id, "LONE_HEADER": int(lone_header)}
        for name, count in (("LEAD", lead), ("TRAIL", trail)):
            # The two counters of a loop that runs `count` times.
            defines[f"{name}_LOW"] = count & 0xff
            defines[f"{name}_HIGH"] = (count >> 8) + (1 if count & 0xff else 0)
        prg = assemble(SOURCE, defines)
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
        # In front of the first check: a machine whose drives both hold a disk
        # skips the suite, it does not fail a check.
        self.choose_drive()
        with check("[control] the drive takes a blank D64 and a command"):
            self.prepare()

        with check("the drive writes a track of $FF and five $5A"):
            answer = self.write_track(lone_header=False)
            if not answer.startswith("00,"):
                raise Failure(f"the drive answered {answer!r}")

        with check("[wrong on master] the drive still takes commands afterwards"):
            self.change_disk(SECOND_IMAGE_PATH)

        with check("the drive writes a track of one sync mark and a header across the end"):
            answer = self.write_track(lone_header=True)
            if not answer.startswith("00,"):
                raise Failure(f"the drive answered {answer!r}")

        with check("[wrong on master] the drive still takes commands after that one too"):
            self.change_disk(THIRD_IMAGE_PATH)

    def change_disk(self, path: str) -> None:
        """Have the drive give up the disk it has written to and take the blank one at `path`."""
        time.sleep(WRITE_BACK_SECONDS)
        self.give_up_disk()
        self.mount(path)
        self.api.drives.reset(self.slot)
        reason = self.api.unreachable_reason(LIVENESS_TIMEOUT_SECONDS)
        if reason:
            raise Failure(reason)

    def cleanup(self) -> None:
        # Only a disk this suite has mounted is given up. When the suite ends
        # before its first mount, the drive is not touched here.
        try:
            self.give_up_disk()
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
                for path in IMAGE_PATHS:
                    ftp_lib.delete_quietly(client, path)
        except Exception:
            pass


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    cli.add_device_arguments(parser, timeout=15.0, colour=False)
    args = parser.parse_args()
    runner = SuiteRunner(args)
    try:
        runner.run()
    except Skip as skip:
        suite_skip(SUITE, str(skip))
        return 0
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
