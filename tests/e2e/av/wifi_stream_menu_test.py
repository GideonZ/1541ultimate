#!/usr/bin/env python3
"""E2E: the Streams menu starts and stops the Wi-Fi streams with the saved settings.

Both streams are started from the menu to the saved destinations, the sound with each of the six
combinations of channel mode and sample rate, and stopped from the menu. A stream started over REST
shows the stop entry, and a REST start takes no notice of the menu settings. A start that fails shows
one popup. Afterwards the settings store holds in memory and in flash what each held before.

    ./run-tests --suite wifi-stream-menu u64
"""

import argparse
import contextlib
import sys
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import stream_receiver as sr  # noqa: E402
import wifi_stream as ws  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_skip, check_start, format_exception,  # noqa: E402
                    suite_fail, suite_ok, suite_skip, teardown_step)
from ui_backend import MODE_OVERLAY, make_browser  # noqa: E402

SUITE = "wifi_stream_menu_test"

STORE = "Data Streams"
DESTINATION = {"video": "WiFi Stream VIC to", "audio": "WiFi Stream Audio to"}
CHANNELS, RATE = "WiFi Audio Channels", "WiFi Audio Sample Rate"
LABEL = {"video": "VIC Stream (WiFi)", "audio": "Audio Stream (WiFi)"}
MODES = {"Auto": "auto", "Stereo": "stereo", "Mono": "mono"}
RATES = {"48 kHz": 48000, "24 kHz": 24000}
MULTICAST_ERROR = "A WiFi stream needs a single host"
SETTLE_SECONDS = 1.0


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


@contextlib.contextmanager
def streams_menu(api: UltimateApi):
    """The open Streams menu and its entries."""
    browser = make_browser(MODE_OVERLAY, api.host, api.rest.password, api.rest.timeout)
    try:
        browser.backend.ensure_ready()
        categories = browser.open_task_menu()
        before = browser.rows()
        browser.choose_overlay_item(categories, "Streams")
        yield browser, browser.wait_for_overlay(before)
    finally:
        browser.close()


def entry(choices: list[str], stream: str) -> tuple[str, bool]:
    """The menu entry of the Wi-Fi stream, and whether it is the one that stops it."""
    found = [choice for choice in choices if choice.endswith(LABEL[stream])]
    expect(len(found) == 1, f"expected one {LABEL[stream]!r} entry, got {choices}")
    # The entry of a running stream has a mark before its name.
    return found[0], found[0].strip() != LABEL[stream]


def choose(api: UltimateApi, stream: str, stop: bool, popup: str = "") -> None:
    """Start or stop `stream` from the menu; with `popup`, the start has to fail with that one popup."""
    with streams_menu(api) as (browser, choices):
        label, stops = entry(choices, stream)
        expect(stops == stop, f"the menu offers to {'stop' if stops else 'start'} the {stream} stream: {choices}")
        browser.choose_overlay_item(choices, label, seek=False)  # and presses ENTER on it
        if stop:
            return
        browser.wait_for_text("Send to")
        browser.press("ENTER")
        if popup:
            browser.wait_for_text(popup)
            browser.press_popup_button("o")
            browser.wait_until_gone(popup)
            time.sleep(SETTLE_SECONDS)
            expect("OK" not in browser.screen(), f"a second popup followed:\n{browser.screen()}")


@contextlib.contextmanager
def preserved_settings(api: UltimateApi):
    """Leave the settings store in memory and in flash as each is now, also when the two differ.

    A start from the menu writes the whole store to flash, so every setting of it is taken."""
    memory = api.configs.category(STORE)
    flash: dict = {}
    try:
        api.configs.load_from_flash(STORE)
        flash = api.configs.category(STORE)
        yield
    finally:
        # Setting a value marks the store as changed, so the save writes it.
        for item, value in flash.items():
            teardown_step(f"restore {item} in flash", lambda i=item, v=value: api.configs.set(STORE, i, v))
        if flash:
            teardown_step("save the settings", lambda: api.configs.save_to_flash(STORE))
        for item, value in memory.items():
            teardown_step(f"restore {item}", lambda i=item, v=value: api.configs.set(STORE, i, v))


def listed(api: UltimateApi, stream: str) -> dict | None:
    found = [e for e in api.streams.running() if e["stream"] == stream and e["interface"] == "wifi"]
    return found[0] if found else None


def run_cases(api: UltimateApi, address: str) -> None:
    video, audio = sr.VideoReceiver(), sr.AudioReceiver("wifi")
    with sr.UdpReceiver(video, name="menu-video") as video_port, \
            sr.UdpReceiver(audio, name="menu-audio") as audio_port:
        destination = {"video": f"{address}:{video_port.port}", "audio": f"{address}:{audio_port.port}"}
        for stream, item in DESTINATION.items():
            api.configs.set(STORE, item, destination[stream])
        for mode_setting, mode in MODES.items():
            for rate_setting, rate in RATES.items():
                with check(f"the menu starts both streams with {mode_setting} and {rate_setting}, and stops them"):
                    api.configs.set(STORE, CHANNELS, mode_setting)
                    api.configs.set(STORE, RATE, rate_setting)
                    choose(api, "video", stop=False)
                    choose(api, "audio", stop=False)
                    pictures = video.snapshot().frames_complete
                    audio.begin_measurement()
                    time.sleep(SETTLE_SECONDS)
                    got = listed(api, "audio")
                    expect(got and (got["ip"], got["channel_mode"], got["sample_rate"])
                           == (destination["audio"], mode, rate), f"the device lists {got}")
                    got = listed(api, "video")
                    expect(got and (got["ip"], got["frame_interval"], got["palette"])
                           == (destination["video"], 1, 0), f"the device lists {got}")
                    stats = audio.snapshot()
                    fault = ws.format_faults(stats, {"channel_mode": mode, "sample_rate": rate})
                    expect(stats.datagrams > 0 and not stats.malformed and fault is None,
                           f"{stats.datagrams} sound packets, {stats.malformed} malformed, {fault}")
                    expect(video.snapshot().frames_complete > pictures, "no picture arrived")
                    choose(api, "video", stop=True)
                    choose(api, "audio", stop=True)
                    expect(not listed(api, "video") and not listed(api, "audio"),
                           f"still running after the menu stop: {api.streams.running()}")
        with check("a stream started over REST shows the stop entry, and REST does not use the menu settings"):
            api.configs.set(STORE, CHANNELS, "Mono")
            api.configs.set(STORE, RATE, "24 kHz")
            ws.start_wifi(api, "audio", destination["audio"])
            got = listed(api, "audio")
            expect(got and (got["channel_mode"], got["sample_rate"]) == ("auto", 48000), f"the device lists {got}")
            choose(api, "audio", stop=True)
            expect(not listed(api, "audio"), "the menu did not stop the stream that REST started")
    with check("a multicast destination gives one popup and starts nothing"):
        api.configs.set(STORE, DESTINATION["video"], f"{api.target.video_group}:11000")
        choose(api, "video", stop=False, popup=MULTICAST_ERROR)
        expect(not listed(api, "video"), "a stream to a multicast group runs")
    check_start("a missing Wi-Fi link gives one popup")
    check_skip("not run: taking the Wi-Fi link down could lose the device")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--receiver", default=None, help="address of this host as the device reaches it over Wi-Fi")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    try:
        ws.require_wifi(api, address)
        with preserved_settings(api):
            try:
                run_cases(api, address)
            finally:
                for stream in ("audio", "video"):
                    teardown_step(f"stop {stream}", lambda s=stream: ws.stop_stream(api, s))
    except ws.Unsupported as exc:
        suite_skip(SUITE, str(exc))
        return 0
    except (Failure, OSError) as exc:
        suite_fail(SUITE, format_exception(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
