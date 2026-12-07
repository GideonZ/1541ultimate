#!/usr/bin/env python3
"""Reproduce #1169: UCI DOS writes whole sectors incorrectly on USB media.

Runs a 6502 UCI client, writes one new file per length, and reads each back over
FTP. The 508-byte USB write and 512-byte /Temp write are controls. The 512- and
891-byte USB writes both contain a complete first sector and fail on 3.15a.

    ./run-tests -H <device> --suite uci-usb-write
"""

import argparse
import ftplib
import sys
import uuid
from pathlib import Path

sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import ftp as ftp_lib  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_count, detail, format_exception,
                    suite_fail, suite_ok, suite_skip)  # noqa: E402
from uci import Uci, interface_present  # noqa: E402
from uci_native import NativeUci  # noqa: E402

SUITE = "uci_usb_write_test"
CONFIG_CATEGORY = "C64 and Cartridge Settings"
CONFIG_ITEM = "Command Interface"
STATUS_OK = b"00,OK"
CASES = (("/Temp", 512), ("usb", 508), ("usb", 512), ("usb", 891))


def payload(length: int) -> bytes:
    return bytes((i * 7 + i // 251 + 3) & 255 for i in range(length))


def command(uci: NativeUci, data: bytes) -> None:
    result = uci.transact(data)
    if result.status_text != STATUS_OK:
        raise Failure(f"UCI command {data[:4].hex(' ')} returned {result.status_text!r}")


def round_trip(uci: NativeUci, ftp: ftplib.FTP, path: str, length: int) -> None:
    directory, name = path.rsplit("/", 1)
    data = payload(length)
    command(uci, b"\x01\x11" + directory.encode("ascii"))
    opened = False
    try:
        command(uci, b"\x01\x02\x06" + name.encode("ascii"))
        opened = True
        command(uci, b"\x01\x05\x00\x00" + data)
    finally:
        if opened:
            command(uci, b"\x01\x03")
    actual = ftp_lib.retrieve(ftp, path)
    if actual != data:
        wrong = [i for i in range(min(len(data), len(actual))) if data[i] != actual[i]]
        detail(f"UCI reported {STATUS_OK!r}; expected {len(data)} bytes, read {len(actual)}")
        raise Failure(f"{len(wrong)} bytes differ at offsets "
                      f"{wrong[0] if wrong else 'none'}..{wrong[-1] if wrong else 'none'}")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser, password=None, timeout=30.0, colour=False)
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password, args.timeout)
    rest_uci = Uci(api.machine)
    original = None
    files: list[str] = []
    failed = False
    agent_started = False

    try:
        with ftp_lib.session(args.host, args.password, args.timeout) as ftp:
            usb = ftp_lib.usb_volumes(ftp)
            if not usb:
                suite_skip(SUITE, "no USB volume attached")
                return 0
            detail(f"USB volume {usb[0]}")
            cases = [(usb[0] if directory == "usb" else directory, length)
                     for directory, length in CASES]
            run_id = uuid.uuid4().hex[:12]
            files = [f"{directory}/uci_{run_id}_{length}.bin"
                     for directory, length in cases]

            try:
                original = api.configs.current(CONFIG_CATEGORY, CONFIG_ITEM)
                if not original:
                    raise Failure(f"missing {CONFIG_ITEM} setting")
                api.configs.set(CONFIG_CATEGORY, CONFIG_ITEM, "Enabled")
                rest_uci.release()
                if not interface_present(rest_uci):
                    raise Failure("command interface registers do not answer")
                api.machine.reset(force=True)
                agent = NativeUci(api.machine, api.runners)
                agent_started = True
                agent.start()

                for (directory, length), path in zip(cases, files):
                    try:
                        with check(f"{directory}: UCI WRITE_DATA {length} bytes matches FTP readback"):
                            round_trip(agent, ftp, path, length)
                    except Failure:
                        failed = True
            finally:
                for path in files:
                    ftp_lib.delete_quietly(ftp, path)
    except Exception as exc:  # noqa: BLE001 - report device and transport failures
        detail(format_exception(exc))
        failed = True
    finally:
        if agent_started:
            try:
                api.machine.reset(force=True)
            except Failure as exc:
                detail(f"C64 reset failed: {exc}")
                failed = True
        if original is not None:
            try:
                api.configs.set(CONFIG_CATEGORY, CONFIG_ITEM, original)
            except Failure as exc:
                detail(f"setting restore failed: {exc}")
                failed = True

    if failed:
        suite_fail(SUITE, "UCI write mismatch or setup/cleanup failure")
        return 1
    suite_ok(SUITE, f"{check_count()} checks")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
