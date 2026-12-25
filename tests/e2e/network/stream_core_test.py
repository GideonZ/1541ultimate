#!/usr/bin/env python3
"""E2E: the short check of the streams and screenshots.

Each of the four streams is started and stopped beside the others with a screenshot
in every state, four screenshot clients run beside both Wi-Fi streams, a stream
started in the menu is stopped over REST, and a wrong option is refused. The parts
come from the stream_states, screenshot_hammer, stream_menu_rest and
stream_start_options suites. At the standard profile and deeper those suites run, and
this one reports SKIP.

The start in the menu saves the Data Streams store to flash once, and flash is put
back at the end with one more write.

    ./run-tests --suite stream-core u64
"""

import argparse
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

for _directory in (bootstrap.directory("e2e", "av"), bootstrap.directory("e2e", "network")):
    sys.path.insert(0, _directory)

import cli  # noqa: E402
import profiles  # noqa: E402
import screenshot_hammer_test as hammer  # noqa: E402
import stream_bench as sb  # noqa: E402
import stream_menu_rest_test as menu  # noqa: E402
import stream_start_options_test as options  # noqa: E402
import wifi_stream as ws  # noqa: E402
from report import suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_core_test"
BUDGETS = {"standard": 30.0, "deep": 30.0}


def states(rig: sb.Rig, level: sb.Level) -> None:
    """Up one stream at a time and down in the same order: 8 steps."""
    rig.stop_all()
    for index, key in enumerate([*rig.keys, *rig.keys]):
        starting = index < len(rig.keys)
        mark = rig.mark()
        try:
            if starting:
                rig.start(*key)
                rig.check(mark, (key,))
            else:
                rig.stop(*key)
                rig.check(mark)
        except sb.Failure as exc:
            raise sb.Failure(f"{'start' if starting else 'stop'} {sb.NAMES[key]}: {exc}") from None


def screenshots(rig: sb.Rig, level: sb.Level) -> None:
    keys = menu.VIDEO_WIFI, menu.AUDIO_WIFI
    totals = {"shots": 0, "503": 0, "stale checks": 0}
    mark = rig.mark()
    for key in keys if rig.wifi else ():
        rig.start(*key)
    def load(limit) -> None:
        start = rig.mark()
        hammer.bars_round(rig, 4, 3, totals)
        hammer.stream_rates(rig, start, rig.bench.now(), limit)

    ws.repeat_once(load)
    rig.check(mark, keys if rig.wifi else (), shot=False)
    rig.stop_all()


def menu_and_rest(rig: sb.Rig, level: sb.Level) -> None:
    menu.prepare(rig)
    rig.menu_starts = 0
    key = menu.AUDIO_WIFI if rig.wifi else (sb.AUDIO, sb.ETHERNET)
    menu.checked(rig, "start in the menu", lambda: menu.menu_start(rig, key), key)
    menu.checked(rig, "stop over REST", lambda: rig.stop(*key))


def refused(rig: sb.Rig, level: sb.Level) -> None:
    mark = rig.mark()
    rig.start(sb.AUDIO, sb.ETHERNET)
    rig.check_streams(mark, ((sb.AUDIO, sb.ETHERNET),))
    options.refusal(rig, sb.VIDEO, "start", f"ip={rig.bench.receiver}:11999&palette=2", 400, options.PALETTE_TEXT)
    mark = rig.mark()
    rig.check_streams(mark)
    rig.stop_all()


CASES = (
    ("each stream on and off beside the others", states, set()),
    ("screenshots beside the Wi-Fi streams", screenshots, {"shots"}),
    ("a stream started in the menu, stopped over REST", menu_and_rest, set()),
    ("a wrong option is refused", refused, set()),
)


def main(argv: list[str] | None = None) -> int:
    if profiles.includes(profiles.STANDARD):
        suite_skip(SUITE, "the standard stream suites cover every part of it")
        return 0
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), menu=True, argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
