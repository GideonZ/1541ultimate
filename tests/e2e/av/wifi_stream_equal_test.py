#!/usr/bin/env python3
"""E2E: Wi-Fi carries the pictures and the sound of the wired stream.

Both interfaces stream at the same time and what arrived is compared afterwards: every Wi-Fi picture
has to equal the wired picture of the same frame, at least 90% of them have to be compared, and every Wi-Fi
sample has to follow from the wired samples of the same moment, in each channel mode at each sample rate.

    ./run-tests --suite wifi-stream-equal u64
"""

import argparse
import sys
import time
from collections.abc import Callable
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import stream_compare as sc  # noqa: E402
import wifi_stream as ws  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, detail, format_exception, suite_fail,  # noqa: E402
                    suite_ok, suite_skip)

SUITE = "wifi_stream_equal_test"

VIDEO_SECONDS = 2.0
AUDIO_SECONDS = 2.0
MAX_LOSS = 0.005                # the Wi-Fi stream loss limit
# The wired stream starts before the Wi-Fi one and stops after it, so that it holds all of it.
MARGIN_SECONDS = 0.3


def record(receiver) -> list[bytes]:
    datagrams: list[bytes] = []
    receiver.tap = lambda data, _now: datagrams.append(data)
    return datagrams


def both(run: ws.Run, api: UltimateApi, stream: str, seconds: float, **options) -> tuple[list, list]:
    """The datagrams of `stream` over Ethernet and, for the same time and longer on neither side, Wi-Fi."""
    start = run.video if stream == "video" else run.audio
    wired = record(start(wifi=False))
    time.sleep(MARGIN_SECONDS)
    wifi = record(start(wifi=True, **options))
    time.sleep(seconds)
    ws.stop_stream(api, stream)
    time.sleep(MARGIN_SECONDS)
    ws.stop_stream(api, stream, wifi=False)
    time.sleep(MARGIN_SECONDS)
    return wired, wifi


def judge(result: sc.Comparison, limit: Callable[[object, str], None]) -> None:
    """A wrong picture or sample fails at once. Too few to compare can be the radio, and is measured again."""
    try:
        result.check()
    except Failure as exc:
        if result.wrong:
            raise
        limit(False, str(exc))
        return
    limit(result.lost <= max(ws.LOSS_FLOOR, MAX_LOSS * result.sent),
          f"{result.what}: {result.lost} of {result.sent} packets lost, "
          f"limit {MAX_LOSS:.1%} or {ws.LOSS_FLOOR} packets")


def pictures(api: UltimateApi, address: str, standard: str) -> None:
    fixtures = (
        ("colour bars", lambda: ws.load_fixture(api, ws.MODE_BARS)),
        ("one colour per frame", lambda: ws.load_fixture(api, ws.MODE_FLIP)),
        ("random pixels", lambda: ws.load_fixture(api, ws.MODE_NOISE)),
        ("BASIC start screen", lambda: ws.show_basic_screen(api)),
    )
    for label, show in fixtures:
        def measure(limit, show=show) -> None:
            with ws.Run(api, address) as run:
                show()
                result = sc.compare_video(*both(run, api, "video", VIDEO_SECONDS))
                judge(result, limit)
                detail(f"{result}, none wrong, frame numbers {result.offset} apart")

        with check(f"{standard}: every picture over Wi-Fi equals the wired one, {label}"):
            ws.repeat_once(measure)


def sound(api: UltimateApi, address: str, standard: str) -> None:
    ws.show_basic_screen(api)
    ws.play_noise(api.machine.writemem)
    for label, options in ws.sound_options():
        def measure(limit, options=options) -> None:
            with ws.Run(api, address) as run:
                wired, wifi = both(run, api, "audio", AUDIO_SECONDS, **options)
                result = sc.compare_audio(wired, wifi, options.get("channel_mode", "auto"),
                                          options.get("sample_rate", 48000))
                judge(result, limit)
                detail(f"{result}, {result.offset} pairs apart")

        with check(f"{standard}: the samples follow from the wired ones, {label}"):
            ws.repeat_once(measure)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--standard", choices=("both", "PAL", "NTSC"), default="both")
    parser.add_argument("--receiver", default=None, help="address of this host as the device reaches it over Wi-Fi")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    original = None
    failure = skipped = ""
    try:
        ws.require_wifi(api, address)
        original = ws.current_standard(api)
        for standard in ws.standards(api, args.standard):
            if standard != ws.current_standard(api):
                ws.set_standard(api, standard)
            pictures(api, address, standard)
            sound(api, address, standard)
    except ws.Unsupported as exc:
        skipped = str(exc)
    except (Failure, OSError) as exc:
        failure = format_exception(exc)
    finally:
        ws.restore_step("silence the SID", lambda: api.machine.reset(force=True))
        if original is not None and original != ws.current_standard(api):
            ws.restore_step("restore the video standard", lambda: ws.set_standard(api, original))
    return ws.close_suite(SUITE, (suite_ok, suite_fail, suite_skip), failure, skipped)


if __name__ == "__main__":
    raise SystemExit(main())
