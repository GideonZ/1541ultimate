#!/usr/bin/env python3
"""E2E: streams started and stopped from the Streams menu together with the REST calls.

For each of the four streams a start in the menu is stopped over REST and the other
way round (the deep profile adds menu with menu and REST with REST). The menu sound
settings give the same packets and list entry as the REST options and no REST start
takes them, a standard change keeps the options of whoever started, a cancelled
"Send to..." changes nothing, and the DMA service leaves the Wi-Fi streams alone.

A start in the menu saves the Data Streams store to flash: 9 writes at the standard
profile, 39 at deep, and one more that restores flash at the end. RAM and flash are
put back as they were.

    ./run-tests --suite stream-menu-rest u64
"""

import argparse
import sys
from itertools import product
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_menu_rest_test"
BUDGETS = {"standard": 55.0, "deep": 180.0}
STORE = "Data Streams"
DESTINATION = {(sb.VIDEO, sb.WIFI): "WiFi Stream VIC to", (sb.AUDIO, sb.WIFI): "WiFi Stream Audio to",
               (sb.VIDEO, sb.ETHERNET): "Stream VIC to", (sb.AUDIO, sb.ETHERNET): "Stream Audio to"}
CHANNELS, RATE = "WiFi Audio Channels", "WiFi Audio Sample Rate"
SOUND = (CHANNELS, RATE)
AUDIO_WIFI, VIDEO_WIFI = (sb.AUDIO, sb.WIFI), (sb.VIDEO, sb.WIFI)


def prepare(rig: sb.Rig) -> None:
    """Point the saved destinations at the receivers, in memory."""
    rig.stop_all()
    for key in rig.keys:
        rig.bench.config_set(STORE, DESTINATION[key], rig.sink(key).address)
    sound_setting(rig, "Auto", "48 kHz")


def sound_setting(rig: sb.Rig, channels: str, rate: str) -> None:
    rig.bench.config_set(STORE, CHANNELS, channels)
    rig.bench.config_set(STORE, RATE, rate)


def menu_options(rig: sb.Rig, key: tuple) -> dict:
    """What a start in the menu uses: the sound settings for Wi-Fi sound, else nothing."""
    if key != AUDIO_WIFI:
        return {}
    channels = str(rig.bench.config_get(STORE, CHANNELS)).strip().lower()
    options = {} if channels == "auto" else {"channel_mode": channels}
    if str(rig.bench.config_get(STORE, RATE)).strip() == "24 kHz":
        options["sample_rate"] = 24000
    return options


def menu_start(rig: sb.Rig, key: tuple) -> None:
    options = menu_options(rig, key)
    rig.bench.menu(*key, True)
    rig.menu_starts += 1
    rig.started(sb.Running(*key, rig.sink(key).address, tuple(options.items()), origin="menu"))


def menu_stop(rig: sb.Rig, key: tuple) -> None:
    rig.bench.menu(*key, False)
    rig.stopped(*key)


def rest_start(rig: sb.Rig, key: tuple, **options: object) -> None:
    rig.start(*key, **options)


def checked(rig: sb.Rig, label: str, action, *keys: tuple, equal: bool = False) -> None:
    mark = rig.mark()
    action()
    if not keys:        # nothing started: silence counts from the end of the action, a walk through the menu
        mark = rig.mark()
    try:
        rig.check_streams(mark, keys)
        if equal:
            rig.check_equal(mark)
    except sb.Failure as exc:
        raise sb.Failure(f"{label}: {exc}") from None


def start_and_stop(rig: sb.Rig, level: sb.Level) -> None:
    """Menu or REST starts, menu or REST stops. A running stream is offered as a stop, whoever started it."""
    prepare(rig)
    for key in rig.keys:
        pairs = list(product(("menu", "rest"), repeat=2)) if level.deep else [("menu", "rest"), ("rest", "menu")]
        for starter, stopper in pairs:
            name = f"{sb.NAMES[key]} started by {starter}, stopped by {stopper}"
            start = menu_start if starter == "menu" else rest_start
            checked(rig, name, lambda k=key, f=start: f(rig, k), key)
            stop = menu_stop if stopper == "menu" else (lambda r, k: r.stop(*k))
            checked(rig, name, lambda k=key, f=stop: f(rig, k))     # menu_stop fails without a stop entry


def one_side_over_the_other(rig: sb.Rig, level: sb.Level) -> None:
    """REST starts again over a stream from the menu; the menu offers only the stop of a running stream."""
    if not level.deep:      # start_and_stop stops a REST stream in the menu, which needs the stop entry
        return
    prepare(rig)
    for key in rig.keys:
        second = rig.sink(("second", key), key[1])
        options = {(sb.AUDIO, sb.WIFI): {"channel_mode": "mono"}, VIDEO_WIFI: {"frame_interval": 2}}.get(key, {})
        checked(rig, f"menu start of {sb.NAMES[key]}", lambda k=key: menu_start(rig, k), key)
        checked(rig, f"REST start of {sb.NAMES[key]} over it",
                lambda k=key, s=second, o=options: rig.start(*k, sink=s, **o), key)
        offers = rig.bench.menu_offers()
        sb.expect(offers[key] == "stop", f"the menu offers {offers} while {sb.NAMES[key]} runs")
        checked(rig, f"menu stop of {sb.NAMES[key]}", lambda k=key: menu_stop(rig, k))


def both_interfaces(rig: sb.Rig, level: sb.Level) -> None:
    """One interface from the menu beside the other over REST, in both orders of start and stop."""
    prepare(rig)
    if not rig.wifi:
        return
    plans = list(product((sb.VIDEO, sb.AUDIO), (sb.WIFI, sb.ETHERNET), (False, True), (False, True)))
    if not level.deep:  # each value and each pair of values
        plans = [(sb.VIDEO, sb.WIFI, False, True), (sb.AUDIO, sb.ETHERNET, True, False)]
    for stream, from_menu, rest_first, stop_rest_first in plans:
        menu_key = (stream, from_menu)
        rest_key = (stream, sb.ETHERNET if from_menu == sb.WIFI else sb.WIFI)
        label = f"{stream}: {from_menu} from the menu, the other over REST"
        starts = [(menu_key, lambda k=menu_key: menu_start(rig, k)), (rest_key, lambda k=rest_key: rig.start(*k))]
        stops = [lambda k=menu_key: menu_stop(rig, k), lambda k=rest_key: rig.stop(*k)]
        for key, start in (starts[::-1] if rest_first else starts):
            checked(rig, label, start, key)
        for stop in (stops[::-1] if stop_rest_first else stops):
            checked(rig, label, stop)


def sound_settings(rig: sb.Rig, level: sb.Level) -> None:
    """Each menu setting gives the packets and the list entry of the REST options of the same value."""
    prepare(rig)
    if not rig.wifi:
        return
    settings = list(product(("Auto", "Stereo", "Mono"), ("48 kHz", "24 kHz")))
    if not level.deep:
        settings = [("Stereo", "24 kHz")]     # auto, 48 kHz: the other cases
    rig.start(sb.AUDIO, sb.ETHERNET)
    for channels, rate in settings:
        sound_setting(rig, channels, rate)
        label = f"menu sound {channels}, {rate}"
        checked(rig, label, lambda: menu_start(rig, AUDIO_WIFI), AUDIO_WIFI, equal=True)
        listed = [e for e in rig.bench.listed() if (e["stream"], e["interface"]) == AUDIO_WIFI]
        rig.stop(*AUDIO_WIFI)
        checked(rig, f"REST as {label}", lambda: rig.start(*AUDIO_WIFI, **menu_options(rig, AUDIO_WIFI)), AUDIO_WIFI)
        again = [e for e in rig.bench.listed() if (e["stream"], e["interface"]) == AUDIO_WIFI]
        sb.expect(listed == again, f"{label}: the menu start lists {listed}, the REST start {again}")
        rig.stop(*AUDIO_WIFI)
    rig.stop_all()


def settings_and_options_stay_apart(rig: sb.Rig, level: sb.Level) -> None:
    """A REST start takes no menu setting, a setting changes no running stream, and neither side takes the
    options or the destination of the other."""
    prepare(rig)
    if not rig.wifi:
        return
    saved = {item: rig.bench.config_get(STORE, item) for item in DESTINATION.values()}
    sound_setting(rig, "Mono", "24 kHz")
    second = rig.sink(("second", AUDIO_WIFI), sb.WIFI)
    checked(rig, "REST start without options while the menu says mono, 24 kHz",
            lambda: rig.start(*AUDIO_WIFI, sink=second), AUDIO_WIFI)
    now = {item: rig.bench.config_get(STORE, item) for item in DESTINATION.values()}
    sb.expect(now == saved, f"a REST start changed the saved destinations from {saved} to {now}")
    rig.stop(*AUDIO_WIFI)
    if level.deep:
        checked(rig, "menu start after a REST start", lambda: menu_start(rig, AUDIO_WIFI), AUDIO_WIFI)
    now = {item: rig.bench.config_get(STORE, item) for item in DESTINATION.values()}
    sb.expect(now == saved, f"a menu start changed the saved destinations from {saved} to {now}")
    sound_setting(rig, "Stereo", "48 kHz")
    checked(rig, "a setting changed while the stream runs", lambda: None)
    rig.stop(*AUDIO_WIFI)
    checked(rig, "the next menu start", lambda: menu_start(rig, AUDIO_WIFI), AUDIO_WIFI)
    rig.stop(*AUDIO_WIFI)
    if not level.deep:      # the video stream has no menu setting; its options are deep's
        return
    rig.start(*VIDEO_WIFI, frame_interval=2, palette=1)
    rig.stop(*VIDEO_WIFI)
    checked(rig, "menu video start after a REST start with options", lambda: menu_start(rig, VIDEO_WIFI), VIDEO_WIFI)
    rig.stop_all()


def standard_change(rig: sb.Rig, level: sb.Level) -> None:
    """The restart for PAL or NTSC keeps the options of whoever started the stream."""
    prepare(rig)
    original = rig.standard
    other = "NTSC" if sb.MODE_FAMILY[original] == "PAL" else "PAL"
    if not rig.wifi:
        return
    for by_menu in (True, False) if level.deep else (True,):    # REST: stream_live_changes
        sound_setting(rig, "Mono", "24 kHz")
        mark = rig.mark()
        if by_menu:
            menu_start(rig, AUDIO_WIFI)
            if level.deep:
                menu_start(rig, VIDEO_WIFI)
            else:
                rig.start(*VIDEO_WIFI)
        else:
            rig.start(*VIDEO_WIFI, frame_interval=2, palette=1)
            rig.start(*AUDIO_WIFI, channel_mode="stereo")
        sound_setting(rig, "Auto", "48 kHz")    # the running streams keep what they started with
        rig.check_streams(mark, (VIDEO_WIFI, AUDIO_WIFI))
        for standard in (other, original):
            label = f"change to {standard}, started by {'the menu' if by_menu else 'REST'}"
            checked(rig, label, lambda s=standard: rig.set_standard(s))
        rig.stop_all()


def cancelled_popup(rig: sb.Rig, level: sb.Level) -> None:
    """ESC in "Send to..." starts nothing and ends nothing, also beside a running stream of the same name."""
    prepare(rig)
    beside = (((sb.AUDIO, sb.ETHERNET), AUDIO_WIFI), (VIDEO_WIFI, (sb.AUDIO, sb.ETHERNET)))
    for running, cancelled in beside if level.deep else beside[:1]:
        if running not in rig.keys or cancelled not in rig.keys:
            continue
        mark = rig.mark()
        rig.start(*running)
        rig.check_streams(mark, (running,))
        checked(rig, f"cancel {sb.NAMES[cancelled]} beside {sb.NAMES[running]}",
                lambda k=cancelled: rig.bench.menu(*k, True, cancel=True))
        rig.stop_all()


def both_menus(rig: sb.Rig, level: sb.Level) -> None:
    """The menu over Telnet and on the C64 screen offer the same for every stream."""
    if not level.deep:
        return
    prepare(rig)
    for key in rig.keys[::2]:
        rig.start(*key)
    screen, telnet = rig.bench.menu_offers("overlay"), rig.bench.menu_offers("telnet")
    sb.expect(screen == telnet, f"the C64 screen offers {screen}, Telnet {telnet}")
    wanted = {key: "stop" if key in rig.model else "start" for key in rig.keys}
    sb.expect(all(screen.get(k) == v for k, v in wanted.items()), f"the menu offers {screen}, expected {wanted}")
    rig.stop_all()


def dma_service(rig: sb.Rig, level: sb.Level) -> None:
    """The DMA service on port 64 is wired only."""
    prepare(rig)
    if not rig.wifi:
        return
    mark = rig.mark()
    rig.start(*VIDEO_WIFI)
    rig.start(*AUDIO_WIFI)
    rig.check_streams(mark, (VIDEO_WIFI, AUDIO_WIFI))
    for stream in (sb.VIDEO, sb.AUDIO) if level.deep else (sb.VIDEO,):
        sink = rig.sink((stream, sb.ETHERNET))

        def dma_start(stream=stream, sink=sink):
            rig.bench.dma(stream, True, sink.address)
            rig.started(sb.Running(stream, sb.ETHERNET, sink.address, origin="dma"))

        def dma_stop(stream=stream):
            rig.bench.dma(stream, False)
            rig.stopped(stream, sb.ETHERNET)

        checked(rig, f"DMA start of {stream}", dma_start, (stream, sb.ETHERNET))
        checked(rig, f"DMA stop of {stream}", dma_stop)
        checked(rig, f"DMA stop of {stream} that is off", dma_stop)
    rig.stop_all()


def counted(case):
    def run(rig: sb.Rig, level: sb.Level) -> None:
        rig.menu_starts = getattr(rig, "menu_starts", 0)
        before = rig.menu_starts
        case(rig, level)
        if rig.menu_starts > before:
            detail(f"{rig.menu_starts - before} starts in the menu, each one flash write")
    return run


CASES = tuple((label, counted(case), needs) for label, case, needs in (
    ("menu and REST start and stop each stream", start_and_stop, set()),
    ("REST over a stream from the menu", one_side_over_the_other, set()),
    ("one interface from the menu, the other over REST", both_interfaces, {"wifi"}),
    ("menu sound settings and REST sound options", sound_settings, {"wifi"}),
    ("settings, options and destinations stay apart", settings_and_options_stay_apart, {"wifi"}),
    ("PAL and NTSC keep the options of whoever started", standard_change, {"wifi"}),
    ("a cancelled Send to", cancelled_popup, set()),
    ("the menu over Telnet and on the C64 screen", both_menus, set()),
    ("DMA service beside Wi-Fi streams", dma_service, {"wifi"}),
))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), menu=True, argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
