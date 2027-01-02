#!/usr/bin/env python3
"""The single-sync-track E2E suite must give up no disk but the one it mounted.

A disk somebody has mounted may carry changes that are not saved, and
unlinking it discards them. So the suite takes a drive without a disk, is
skipped when there is none, and unlinks and removes a disk only while the drive
reports the image the suite mounted there.
"""
from __future__ import annotations

import argparse
import sys
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e" / "drive"))
import d64_single_sync_track_test as suite
from api import DriveInfo
from report import Failure, suite_fail, suite_ok

SOMEBODYS_DISK = "work-in-progress.d64"


class FakeDrives:
    """The drives of a machine, and every call that changes one of them."""

    def __init__(self, images: dict[str, str]) -> None:
        self.images = dict(images)
        self.calls: list[tuple[str, str]] = []

    def list(self) -> dict[str, DriveInfo]:
        return {slot: DriveInfo(slot=slot, enabled=True, bus_id=8 + index, type="1541",
                                rom="1541", image_file=image, image_path="")
                for index, (slot, image) in enumerate(sorted(self.images.items()))}

    def get(self, slot: str) -> DriveInfo:
        return self.list()[slot]

    def mount(self, slot: str, image: str, type: str | None = None,
              mode: str | None = None) -> None:
        self.calls.append(("mount", slot))
        self.images[slot] = image.rsplit("/", 1)[-1]

    def unlink(self, slot: str) -> None:
        self.calls.append(("unlink", slot))

    def remove(self, slot: str) -> None:
        self.calls.append(("remove", slot))
        self.images[slot] = ""

    def set_mode(self, slot: str, mode: str) -> None:
        self.calls.append(("set_mode", slot))

    def on(self, slot: str) -> None:
        self.calls.append(("on", slot))

    def off(self, slot: str) -> None:
        self.calls.append(("off", slot))

    def reset(self, slot: str) -> None:
        self.calls.append(("reset", slot))

    def given_up(self) -> list[tuple[str, str]]:
        return [call for call in self.calls if call[0] in ("unlink", "remove")]


def runner_for(images: dict[str, str]) -> tuple[suite.SuiteRunner, FakeDrives]:
    args = argparse.Namespace(host="192.0.2.1", password="", timeout=1.0)
    runner = suite.SuiteRunner(args)
    drives = FakeDrives(images)
    runner.api = mock.Mock()
    runner.api.drives = drives
    runner.api.unreachable_reason.return_value = ""
    runner.store = mock.Mock()
    return runner, drives


def cleanup(runner: suite.SuiteRunner) -> None:
    with mock.patch.object(suite.ftp_lib, "session", side_effect=OSError("no device")):
        runner.cleanup()


class DiskOwnershipTest(unittest.TestCase):
    def test_takes_the_drive_without_a_disk(self):
        for images, expected in (({"a": "", "b": ""}, "b"),
                                 ({"a": "", "b": SOMEBODYS_DISK}, "a"),
                                 ({"a": SOMEBODYS_DISK, "b": ""}, "b"),
                                 ({"a": ""}, "a")):
            with self.subTest(images=images):
                runner, _ = runner_for(images)
                runner.choose_drive()
                self.assertEqual(runner.slot, expected)

    def test_skips_when_every_drive_holds_a_disk(self):
        runner, drives = runner_for({"a": SOMEBODYS_DISK, "b": SOMEBODYS_DISK})
        with self.assertRaises(suite.Skip):
            runner.run()
        cleanup(runner)
        self.assertEqual(drives.calls, [])

    def test_failure_before_the_mount_gives_up_no_disk(self):
        # Drive b holds somebody's disk, and the upload of the suite's first
        # image fails: nothing has been mounted, so nothing is given up.
        runner, drives = runner_for({"a": "", "b": SOMEBODYS_DISK})
        runner.store.side_effect = Failure("FTP refused the upload")
        runner.choose_drive()
        with self.assertRaises(Failure):
            runner.prepare()
        cleanup(runner)
        self.assertEqual(drives.given_up(), [])
        self.assertEqual(drives.images, {"a": "", "b": SOMEBODYS_DISK})
        self.assertNotIn("b", {slot for _, slot in drives.calls})

    def test_gives_up_its_own_disk(self):
        runner, drives = runner_for({"a": "", "b": ""})
        runner.choose_drive()
        runner.prepare()
        cleanup(runner)
        self.assertEqual(drives.given_up(), [("unlink", "b"), ("remove", "b")])
        self.assertEqual(drives.images["b"], "")

    def test_leaves_a_disk_that_replaced_its_own(self):
        runner, drives = runner_for({"a": "", "b": ""})
        runner.choose_drive()
        runner.prepare()
        drives.images["b"] = SOMEBODYS_DISK
        with mock.patch.object(suite.time, "sleep"):
            with self.assertRaises(Failure):
                runner.change_disk(suite.SECOND_IMAGE_PATH)
        cleanup(runner)
        self.assertEqual(drives.given_up(), [])
        self.assertEqual(drives.images["b"], SOMEBODYS_DISK)


if __name__ == "__main__":
    result = unittest.main(exit=False).result
    if result.wasSuccessful():
        suite_ok("d64_single_sync_track_disk_test")
    else:
        suite_fail("d64_single_sync_track_disk_test", "disk ownership regressions failed")
    raise SystemExit(not result.wasSuccessful())
