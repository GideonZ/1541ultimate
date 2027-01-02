#!/usr/bin/env python3
"""E2E: a C64 reads a file from a D64 in the emulated 1541, and Software IEC answers.

The short check of the whole path a disk game needs: the image is mounted, a
program starts on the C64, and the KERNAL opens and reads a file over the IEC
bus from the 1541 emulation, byte for byte. The same program then reads the status
of the Software IEC drive. The other drive suites check single features.

Works on every target. The suite uses drive A and the Software IEC drive, and puts
their settings and a disk that was in drive A back afterwards.
"""

from __future__ import annotations

import argparse
import posixpath
import sys
import uuid
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
sys.path.insert(0, bootstrap.directory("e2e", "filemanager"))
sys.path.insert(0, bootstrap.directory("e2e", "io", "iec"))
sys.path.insert(0, bootstrap.directory("e2e", "lib"))
import cli  # noqa: E402
import ftp  # noqa: E402
from api import UltimateApi  # noqa: E402
from config_snapshot import Snapshot  # noqa: E402
from iec_agent import CLOSE, OPEN, READ_TO_EOI, Agent  # noqa: E402
from prg_context_menu_test import build_d64  # noqa: E402
from report import (Failure, check, detail, format_exception, suite_fail,  # noqa: E402
                    suite_ok, teardown_step)

SUITE = "d64_read_test"
STORE = "Drive A Settings"
SOFTIEC_STORE = "SoftIEC Drive Settings"
DEVICE = 8
SOFTIEC_DEVICE = 11
NAME = "PAYLOAD"
# Not text, and no two neighbours alike, so a lost or doubled byte shows.
PAYLOAD = bytes((i * 37 + 13) & 0xFF for i in range(200))


def run(args: argparse.Namespace) -> None:
    api = UltimateApi(args.host, args.password or None, args.timeout)
    before = api.drives.get("a")
    for slot in ("a", "b"):
        drive = api.drives.list().get(slot)
        taken = (SOFTIEC_DEVICE,) if slot == "a" else (DEVICE, SOFTIEC_DEVICE)
        if drive and drive.enabled and drive.bus_id in taken:
            raise Failure(f"device {drive.bus_id} is already in use by drive {slot!r}")
    saved = Snapshot(args.host, {store: api.configs.category(store)
                                 for store in (STORE, SOFTIEC_STORE)})
    path = f"/Temp/rd{uuid.uuid4().hex[:6]}.d64"

    def restore_settings() -> None:
        _, refused = saved.restore(api)
        if refused:
            raise Failure(f"settings restoration refused: {refused}")

    try:
        with check("a D64 is mounted in drive A as a 1541"):
            with ftp.session(args.host, args.password or None) as client:
                ftp.store(client, path, build_d64("READ TEST", NAME, PAYLOAD))
            api.configs.set(STORE, "Drive Bus ID", DEVICE)
            api.drives.set_mode("a", "1541")
            api.drives.on("a")
            api.drives.mount("a", path, type="d64", mode="readonly")
            mounted = api.drives.get("a")
            if posixpath.basename(path) not in mounted.image_file:
                raise Failure(f"drive A reports {mounted.image_file!r}, expected {path}")

        agent = Agent(api)
        with check("a program sent over REST starts on the C64"):
            agent.start()

        with check(f"the KERNAL reads the file's {len(PAYLOAD)} bytes from device {DEVICE}"):
            agent.call(OPEN, data=f"{NAME},P,R".encode(), device=DEVICE)
            data = agent.call(READ_TO_EOI, device=DEVICE, expect=len(PAYLOAD))
            agent.call(CLOSE, device=DEVICE)
            if data != PAYLOAD:
                raise Failure(f"read {len(data)} bytes, {data[:16].hex(' ')}..., "
                              f"expected {len(PAYLOAD)}, {PAYLOAD[:16].hex(' ')}...")

        with check(f"the Software IEC drive reports its status as device {SOFTIEC_DEVICE}"):
            api.configs.set(SOFTIEC_STORE, "Soft Drive Bus ID", SOFTIEC_DEVICE)
            api.configs.set(SOFTIEC_STORE, "IEC Drive", "Enabled")
            agent.call(OPEN, channel=15)
            detail(repr(agent.status(range(100))))
            agent.call(CLOSE, channel=15)
    finally:
        # One step each: a drive that refuses to give up its disk still gets its settings back.
        teardown_step("remove the disk from drive A", lambda: api.drives.remove("a"))
        teardown_step("restore the drive settings", restore_settings)
        if before.mounted:
            teardown_step("mount the disk drive A had", lambda: api.drives.mount(
                "a", posixpath.join(before.image_path, before.image_file)))

        def remove_image() -> None:
            with ftp.session(args.host, args.password or None) as client:
                client.delete(path)
        teardown_step("remove the disk image", remove_image)
        teardown_step("return the C64 to BASIC", lambda: api.machine.reset(force=True))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_device_arguments(parser)
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:  # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
