#!/usr/bin/env python3
# E2E: Verifies that UCI DOS SET_TIME followed by GET_TIME returns the time that was set.

"""End-to-end check that the clock set over the Ultimate Command Interface reads back.

Ultimate DOS has two clock commands on the command interface, GET_TIME ($26)
and SET_TIME ($27). A client that sets the time and reads it straight back
expects to get what it set, whatever the time zone and whatever the season.

The C64 Ultimate target builds software/io/rtc/rtc_dummy.cc, whose
Rtc::set_time() fills a `struct tm` on the stack, leaves tm_isdst unset and
calls mktime(). A positive stray tm_isdst makes mktime treat the wall time as
daylight-saving time, so in a zone that has DST a winter time is stored one
hour early and a summer time is stored correctly. get_time() reads back
through localtime_r. The Ultimate 64 Elite builds rtc_i2c.cc, which stores the
wall-clock fields in the chip without conversion, so it is the control.

For each zone in ZONES (one with DST, one without) and each test value (a
winter and a summer date) the suite sends SET_TIME, records the device's own
answer, sends GET_TIME at once and records that, then sends GET_TIME again
after a pause. A cell passes when the immediate GET_TIME equals the value that
was set to within two seconds. Nothing is tuned to expected colours: a cell
that fails is reported as failed with the signed difference in seconds.

The UCI commands are issued by 6502 code on the C64 (tests/e2e/lib/uci_native.py
and uci_agent.asm), not over DMA. The agent runs with interrupts off and keeps
the CPU until the machine is reset, so the suite resets the C64 on the way out.

Settings, all runtime only (the suite never saves the configuration to flash):
  Command Interface    enabled for the run, restored on exit
  TimeZone             set per zone, restored on exit
  SNTP Enable          left as found, but the clock only follows TimeZone while
                       it is enabled (start_sntp() applies TZ), and a time zone
                       change restarts SNTP, whose first request arrives after
                       a short random delay. The suite therefore waits for the
                       clock to agree with the host before each SET/GET pair,
                       so that a resync is unlikely to land between them.

The suite leaves the clock correct: after restoring the zone it restarts SNTP
and waits for the clock to agree with the host, and if SNTP is disabled or never
answers it sets the clock from the host's time and says so.

Needs the host's time zone database (the standard library's zoneinfo).
"""

import argparse
import re
import sys
import time
from datetime import UTC, datetime, timedelta
from pathlib import Path
from zoneinfo import ZoneInfo

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
import targets  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (  # noqa: E402
    Failure, check, check_fail, check_ok, check_start, detail, format_exception,
    section, suite_fail, suite_ok, warn)
from uci import Uci, interface_present  # noqa: E402
from uci_native import NativeUci  # noqa: E402

CONFIG_CATEGORY = "C64 and Cartridge Settings"
CFG_CMD_IF = "Command Interface"
NET_CATEGORY = "Network Settings"
CFG_SNTP = "SNTP Enable"
CFG_ZONE = "TimeZone"

TARGET_DOS = 0x01
DOS_CMD_GET_TIME = 0x26
DOS_CMD_SET_TIME = 0x27

# Menu name of the zone, and the IANA zone the host uses to work out what the
# device's wall clock should read (software/io/rtc/tests/timezones_test.cc).
ZONES = (
    ("Western Europe", "Europe/Paris"),     # has DST
    ("Iceland", "Atlantic/Reykjavik"),      # UTC+0, no DST
)
KNOWN_ZONES = dict(ZONES)
VALUES = (
    ("winter", datetime(2026, 12, 15, 12, 0, 0)),
    ("summer", datetime(2026, 6, 15, 12, 0, 0)),
)

TOLERANCE_SECONDS = 2
LATER_GET_SECONDS = 5.0
# lwIP's SNTP client waits a random delay of up to five seconds after sntp_init().
SNTP_SETTLE_SECONDS = 8.0
SYNC_TIMEOUT_SECONDS = 60.0
SYNC_POLL_SECONDS = 3.0

GET_REPLY = re.compile(rb"^(\d{4})/(\d\d)/(\d\d) (\d\d):(\d\d):(\d\d)$")
SET_REPLY = re.compile(rb"^[A-Za-z]{3} (\d{4})/(\d\d)/(\d\d) (\d\d):(\d\d):(\d\d)$")


def parse_reply(raw: bytes, pattern: re.Pattern) -> datetime | None:
    match = pattern.match(raw)
    if not match:
        return None
    try:
        return datetime(*(int(g) for g in match.groups()))
    except ValueError:
        return None


def seconds_between(later: datetime | None, earlier: datetime) -> int | None:
    return None if later is None else int((later - earlier).total_seconds())


class Clock:
    """GET_TIME and SET_TIME over one UCI driver, keeping the raw bytes."""

    def __init__(self, uci) -> None:
        self.uci = uci

    def get(self) -> tuple[bytes, bytes, datetime | None]:
        reply = self.uci.transact(bytes([TARGET_DOS, DOS_CMD_GET_TIME]))
        return reply.data, reply.status_text, parse_reply(reply.data, GET_REPLY)

    def set(self, when: datetime) -> tuple[bytes, bytes, bytes, datetime | None]:
        command = bytes([TARGET_DOS, DOS_CMD_SET_TIME, when.year - 1900, when.month,
                         when.day, when.hour, when.minute, when.second])
        reply = self.uci.transact(command)
        return command, reply.data, reply.status_text, parse_reply(reply.data, SET_REPLY)


def host_wall_clock(iana: str) -> datetime:
    """What the device's local clock should read right now in a zone."""
    return datetime.now(UTC).astimezone(ZoneInfo(iana)).replace(tzinfo=None)


def wait_for_sync(clock: Clock, iana: str, timeout: float) -> int | None:
    """Poll GET_TIME until it is within the tolerance of the host; None on timeout."""
    deadline = time.monotonic() + timeout
    while True:
        _, _, got = clock.get()
        offset = seconds_between(got, host_wall_clock(iana))
        if offset is not None and abs(offset) <= TOLERANCE_SECONDS:
            return offset
        if time.monotonic() > deadline:
            detail(f"last offset to the host before giving up: {offset} s")
            return None
        time.sleep(SYNC_POLL_SECONDS)


def run_cell(clock: Clock, zone: str, label: str, when: datetime) -> dict:
    """One SET/GET pair. Returns the record; the caller decides what a failure means."""
    command, set_data, set_status, set_parsed = clock.set(when)
    get_data, get_status, get_parsed = clock.get()
    time.sleep(LATER_GET_SECONDS)
    later_data, later_status, later_parsed = clock.get()
    delta = seconds_between(get_parsed, when)
    later_delta = seconds_between(later_parsed, when + timedelta(seconds=LATER_GET_SECONDS))
    return {
        "zone": zone, "label": label, "set": when, "command": command,
        "set_data": set_data, "set_status": set_status,
        "set_delta": seconds_between(set_parsed, when),
        "get_data": get_data, "get_status": get_status, "get_delta": delta,
        "later_data": later_data, "later_status": later_status, "later_delta": later_delta,
        "passed": delta is not None and abs(delta) <= TOLERANCE_SECONDS,
    }


def describe(record: dict) -> str:
    def shown(data: bytes, status: bytes, delta: int | None) -> str:
        return f"{data.decode('latin-1')!r} [{status.decode('latin-1')}] ({delta:+d} s)" \
            if delta is not None else f"{data!r} [{status!r}] (unparsed)"
    return (f"set {record['set']:%Y-%m-%d %H:%M:%S}; command {record['command'].hex(' ')}; "
            f"SET answered {shown(record['set_data'], record['set_status'], record['set_delta'])}; "
            f"GET {shown(record['get_data'], record['get_status'], record['get_delta'])}; "
            f"GET +{LATER_GET_SECONDS:.0f}s "
            f"{shown(record['later_data'], record['later_status'], record['later_delta'])}")


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Verify that DOS SET_TIME is read back unchanged by GET_TIME, per "
                    "time zone and season.")
    cli.add_device_arguments(parser, password=None, timeout=30.0, colour=False)
    parser.add_argument("-b", "--busy-timeout", type=float, default=15.0,
                        help="How long one command may stay in Command Busy before it "
                             "counts as wedged.")
    parser.add_argument("--keep-config", action="store_true",
                        help="Don't restore the zone, SNTP and Command Interface settings "
                             "(the clock is still resynchronised).")
    args = parser.parse_args()

    target = targets.parse(args.host)
    device = UltimateApi(target.device, args.password, args.timeout)
    computer = UltimateApi(target.computer, args.password, args.timeout)
    rest_uci = Uci(computer.machine, args.busy_timeout)

    original: dict[tuple[str, str], str] = {}
    records: list[dict] = []
    interface_enabled = False
    agent_started = False
    setup_failed = False
    cleanup_ok = True
    clock: Clock | None = None
    start_offset: int | None = None

    try:
        with check("identify the device"):
            info = device.info()
            detail(f"product {info.product!r}, firmware {info.firmware_version!r}, "
                   f"fpga {info.fpga_version!r}, other fields {info.extra}")

        with check("read the settings the suite changes"):
            for category, item in ((CONFIG_CATEGORY, CFG_CMD_IF), (NET_CATEGORY, CFG_SNTP),
                                   (NET_CATEGORY, CFG_ZONE)):
                value = device.configs.current(category, item)
                if not value:
                    raise Failure(f"this device does not report {category!r} / {item!r}")
                original[(category, item)] = value
            detail(f"current: {dict((i, v) for (_, i), v in original.items())}")

        with check("enable the Command Interface registers at $DF1B-$DF1F"):
            device.configs.set(CONFIG_CATEGORY, CFG_CMD_IF, "Enabled")
            interface_enabled = True
            rest_uci.release()
        if not interface_present(rest_uci):
            raise Failure("$DF1B-$DF1F all read $FF, so no command interface is present")

        with check("start the 6502 agent"):
            computer.machine.reset(force=True)
            agent_started = True
            agent = NativeUci(computer.machine, computer.runners, args.busy_timeout)
            agent.start()
            clock = Clock(agent)

        original_zone = original[(NET_CATEGORY, CFG_ZONE)]
        original_iana = KNOWN_ZONES.get(original_zone)
        section("clock before the run")
        if original_iana:
            _, _, got = clock.get()
            start_offset = seconds_between(got, host_wall_clock(original_iana))
            detail(f"zone {original_zone!r}: device clock {got}, offset to the host "
                   f"{start_offset} s")
        else:
            detail(f"zone {original_zone!r} is not in this suite's table; no offset taken")

        for zone, iana in ZONES:
            section(f"zone {zone!r}")
            with check(f"set TimeZone to {zone!r} (runtime only)"):
                device.configs.set(NET_CATEGORY, CFG_ZONE, zone)
                if device.configs.current(NET_CATEGORY, CFG_ZONE) != zone:
                    raise Failure("the zone did not read back")
            detail(f"SNTP Enable is {device.configs.current(NET_CATEGORY, CFG_SNTP)!r}; "
                   f"waiting {SNTP_SETTLE_SECONDS:.0f} s for its first request, then for "
                   f"the clock to agree with the host")
            time.sleep(SNTP_SETTLE_SECONDS)
            check_start(f"the clock agrees with the host in {zone!r} before the pairs")
            offset = wait_for_sync(clock, iana, SYNC_TIMEOUT_SECONDS)
            if offset is None:
                # Not a verdict on the firmware under test; the cells below still run.
                check_fail("no sync within the time allowed (SNTP unreachable or disabled?)")
                warn("the pairs below run without a synchronised clock")
            else:
                check_ok(f"offset {offset} s")

            for label, when in VALUES:
                name = f"{zone} {label} {when:%Y-%m-%d %H:%M:%S}: SET_TIME then GET_TIME"
                check_start(name)
                record = run_cell(clock, zone, label, when)
                records.append(record)
                detail(describe(record))
                if record["passed"]:
                    check_ok()
                else:
                    check_fail(f"GET_TIME differs from the value set by "
                               f"{record['get_delta']} s")

    except Failure as exc:
        setup_failed = True
        suite_fail("uci_time_roundtrip_test", format_exception(exc))
    finally:
        # Leave the clock right: the pairs above left it on a made-up date. The zone
        # goes back first, then SNTP is restarted, which asks for the time again.
        if original and clock is not None and not args.keep_config:
            zone = original[(NET_CATEGORY, CFG_ZONE)]
            iana = KNOWN_ZONES.get(zone)
            try:
                with check(f"restore TimeZone {zone!r} and SNTP, then resynchronise the clock"):
                    device.configs.set(NET_CATEGORY, CFG_ZONE, zone)
                    sntp = original[(NET_CATEGORY, CFG_SNTP)]
                    if sntp == "Enabled":
                        device.configs.set(NET_CATEGORY, CFG_SNTP, "Disabled")
                        device.configs.set(NET_CATEGORY, CFG_SNTP, "Enabled")
                        time.sleep(SNTP_SETTLE_SECONDS)
                    else:
                        device.configs.set(NET_CATEGORY, CFG_SNTP, sntp)
                    if iana is None:
                        warn(f"zone {zone!r} is not in this suite's table: the clock "
                             f"was not verified")
                    elif sntp == "Enabled" and wait_for_sync(clock, iana,
                                                             SYNC_TIMEOUT_SECONDS) is not None:
                        detail("the clock follows the host again (SNTP)")
                    else:
                        # SNTP off or silent: set the host's time. In a zone with DST
                        # this goes through the very path under test, so it is read
                        # back, and a remaining difference is reported, not hidden.
                        clock.set(host_wall_clock(iana).replace(microsecond=0))
                        offset = wait_for_sync(clock, iana, 0.0)
                        if offset is None:
                            raise Failure("the clock could not be set to the host's time")
                        detail(f"the clock was set from the host; offset {offset} s")
            except Failure as exc:
                cleanup_ok = False
                detail(f"clock restore failed: {format_exception(exc)}")
        if agent_started:
            # The agent runs with interrupts off and never returns, so the machine
            # has to be reset before anything else can use it.
            try:
                with check("reset the C64 so the 6502 agent releases the machine"):
                    computer.machine.reset(force=True)
            except Failure:
                cleanup_ok = False
        if interface_enabled:
            if not rest_uci.release():
                warn("the command interface did not return to Idle")
        if original and not args.keep_config:
            for (category, item), value in original.items():
                if category == NET_CATEGORY:
                    continue  # restored above, with the clock
                try:
                    with check(f"restore {item!r} to {value!r}"):
                        device.configs.set(category, item, value)
                except Failure:
                    cleanup_ok = False
            if clock is None:
                # The agent never started, so the clock was not touched; still put the
                # network items back if they were read.
                for (category, item), value in original.items():
                    if category == NET_CATEGORY:
                        try:
                            device.configs.set(category, item, value)
                        except Failure:
                            cleanup_ok = False

    section("summary")
    if start_offset is not None:
        detail(f"clock offset to the host before the run: {start_offset} s")
    all_ok = cleanup_ok and not setup_failed
    for record in records:
        detail(f"{record['zone']} / {record['label']}: "
               f"{'PASS' if record['passed'] else 'FAIL'}; {describe(record)}")
        all_ok = all_ok and record["passed"]
    if len(records) != len(ZONES) * len(VALUES):
        all_ok = False
    detail(f"cleanup: {'ok' if cleanup_ok else 'FAILED'}")

    if all_ok:
        suite_ok("uci_time_roundtrip_test")
        return 0
    suite_fail("uci_time_roundtrip_test", "see the summary above")
    return 1


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except Failure as exc:
        suite_fail("uci_time_roundtrip_test", format_exception(exc))
        raise SystemExit(1)
