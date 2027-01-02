#!/usr/bin/env python3
"""E2E: every option of the stream start calls, judged by the packets and by the list.

audio:start_wifi with each channel_mode and sample_rate, video:start_wifi with each
palette and frame_interval, video:start with each palette, every form of `ip`, the
options of one stream beside those of another, a new start with other options on a
running stream, and every value the calls refuse, each with a stream running and
with none. The deep profile takes all products and all 30 changes of the sound
setting; below it every value and every pair of values.

    ./run-tests --suite stream-start-options u64
"""

import argparse
import ipaddress
import json
import sys
from itertools import pairwise, product
from pathlib import Path
from urllib.parse import quote

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
import wifi_stream as ws  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_start_options_test"
BUDGETS = {"standard": 40.0, "deep": 170.0}
VIDEO_WIFI, AUDIO_WIFI = (sb.VIDEO, sb.WIFI), (sb.AUDIO, sb.WIFI)
VIDEO_WIRED, AUDIO_WIRED = (sb.VIDEO, sb.ETHERNET), (sb.AUDIO, sb.ETHERNET)
CHANNELS = (None, "auto", "stereo", "mono")
RATES = (None, 48000, 24000)
PALETTES = (None, 0, 1)
INTERVALS = (None, 1, 2, 3, 50, 255)
PALETTE_PERIOD_S = 1.0          # doc/stream_formats.md: once a second and after a change

# (stream, command, parameters beside a good `ip`, error texts) of start calls that are refused with 400.
CHANNEL_TEXT = "Channel_mode must be auto, stereo or mono"
INTERVAL_TEXT = "Frame_interval must be a whole number from 1 to 255"
RATE_TEXT = "Sample_rate must be 24000 or 48000"
PALETTE_TEXT = "Palette must be 0 or 1 and is only valid for the video stream"
DEBUG_TEXT = "The debug stream is sent over Ethernet only"
REFUSED = [
    *[(sb.AUDIO, "start_wifi", f"channel_mode={v}", CHANNEL_TEXT)
      for v in ("", "left", "Mono", "AUTO", "mono%20", "mono&channel_mode=left", "m" * 120)],
    *[(sb.VIDEO, "start_wifi", f"frame_interval={v}", INTERVAL_TEXT)
      for v in ("", "0", "256", "-1", "%2B1", "1.5", "abc", "1e1", "2%20", "99999999999999999999",
                "2&frame_interval=0")],
    *[(sb.AUDIO, "start_wifi", f"sample_rate={v}", RATE_TEXT)
      for v in ("", "0", "44100", "96000", "-24000", "%2B48000", "048000", "48000.0", "48k")],
    *[(sb.VIDEO, "start_wifi", f"palette={v}", PALETTE_TEXT) for v in ("", "2", "-1", "01", "true")],
    *[(sb.VIDEO, "start", f"palette={v}", PALETTE_TEXT) for v in ("", "2", "01")],
    (sb.AUDIO, "start_wifi", "palette=0", PALETTE_TEXT),
    (sb.AUDIO, "start", "palette=1", PALETTE_TEXT),
    (sb.VIDEO, "start_wifi", "channel_mode=mono", "Channel_mode is only valid for the audio stream"),
    (sb.VIDEO, "start_wifi", "sample_rate=24000", "Sample_rate is only valid for the audio stream"),
    (sb.AUDIO, "start_wifi", "frame_interval=2", "Frame_interval is only valid for the video stream"),
    (sb.VIDEO, "start", "frame_interval=2", "Function start does not have parameter frame_interval"),
    (sb.AUDIO, "start", "sample_rate=24000", "Function start does not have parameter sample_rate"),
    (sb.AUDIO, "start", "channel_mode=mono", "Function start does not have parameter channel_mode"),
    (sb.AUDIO, "start_wifi", "encoding=rice", "Function start_wifi does not have parameter encoding"),
    (sb.VIDEO, "start", "encoding=raw", "Function start does not have parameter encoding"),
    (sb.VIDEO, "start_wifi", "colour=1", "Function start_wifi does not have parameter colour"),
    (sb.VIDEO, "start_wifi", "Palette=1", "Function start_wifi does not have parameter Palette"),
    (sb.VIDEO, "stop_wifi", "palette=1", "Function stop_wifi does not have parameter palette"),
    (sb.DEBUG, "start_wifi", "", DEBUG_TEXT),
    (sb.DEBUG, "stop_wifi", None, DEBUG_TEXT),
]


def options_of(**values: object) -> dict:
    return {name: value for name, value in values.items() if value is not None}


VIDEO_SETTINGS = [options_of(palette=p, frame_interval=i) for p, i in product(PALETTES, INTERVALS)]
SOUND_SETTINGS = [options_of(channel_mode=c, sample_rate=r) for c, r in product(CHANNELS, RATES)]


def video_effect(rig: sb.Rig, key: tuple, mark: float, pictures: int) -> None:
    """The frame numbers step by frame_interval, and palette packets are there exactly when asked for."""
    running = rig.model[key]
    sink = rig.sink_of(running)
    data = sink.datagrams(rig.since(mark))
    palettes = [d for d in data if sb.sr.is_palette_datagram(d)]
    if running.palette:
        rig.bench.wait(lambda: any(sb.sr.is_palette_datagram(d) for d in sink.datagrams(mark)),
                       2 * PALETTE_PERIOD_S, f"a palette packet of {sb.NAMES[key]}")
    else:
        sb.expect(not palettes, f"{len(palettes)} palette packets in {sb.NAMES[key]} without palette=1")
    if pictures < 2:
        return
    frames = [d[2] | d[3] << 8 for d in data if not sb.sr.is_palette_datagram(d) and d[5] >> 7]
    steps = [(b - a) & 0xFFFF for a, b in pairwise(frames)]
    sb.expect(steps, f"{sb.NAMES[key]}: fewer than two pictures")
    sb.expect(min(steps) == running.interval and not any(s % running.interval for s in steps),
              f"{sb.NAMES[key]}: frame numbers step by {sorted(set(steps))}, frame_interval {running.interval}")


def start_and_check(rig: sb.Rig, starts: list[tuple], pictures: int = 2, shot: bool = False,
                    equal: bool = False) -> None:
    """Start or restart streams, then check every running stream."""
    mark = rig.mark()
    for key, options in starts:
        rig.start(*key, **options)
    touched = tuple(key for key, _ in starts)
    what = ", ".join(f"{sb.NAMES[key]} {options}" for key, options in starts)
    try:
        rig.check_streams(mark, touched, pictures)
        for running in list(rig.model.values()):
            if running.stream == sb.VIDEO:
                # Three pictures give two steps; an interval of seconds gets two pictures.
                video_effect(rig, running.key, mark, pictures if running.key in touched else 0)
        if equal:
            rig.check_equal(rig.since(mark))
        if shot:
            rig.check_screenshot(mark)
    except sb.Failure as exc:
        raise sb.Failure(f"after start of {what}: {exc}") from None


def every_value(rig: sb.Rig, level: sb.Level) -> None:
    """Each video setting with a sound setting in the same round: 18 and 12. Below deep the slow frame
    intervals are run with one palette value."""
    rig.stop_all()
    slow_done = set()
    videos = [v for v in VIDEO_SETTINGS if level.deep or v.get("frame_interval", 1) <= 3 or "palette" not in v]
    for index, video in enumerate(videos):
        interval = video.get("frame_interval", 1)
        pictures = 3 if level.deep and interval <= 3 else 2
        if not level.deep and interval > 3:     # the step of a slow interval is checked once
            # 255 is one frame in five seconds: its step is deep's.
            pictures = 1 if interval in slow_done or interval == 255 else 2
            slow_done.add(interval)
        start_and_check(rig, [(AUDIO_WIFI, SOUND_SETTINGS[index % len(SOUND_SETTINGS)]), (VIDEO_WIFI, video)],
                        pictures)
    detail(f"{len(videos)} video and {len(SOUND_SETTINGS)} sound settings")


def wired_options(rig: sb.Rig, level: sb.Level) -> None:
    rig.stop_all()
    for palette in PALETTES:
        start_and_check(rig, [(VIDEO_WIRED, options_of(palette=palette))], shot=level.deep)
    start_and_check(rig, [(AUDIO_WIRED, {})])
    start_and_check(rig, [((sb.DEBUG, sb.ETHERNET), {})])
    rig.stop_all()


def palette_packets(rig: sb.Rig, level: sb.Level) -> None:
    """Once a second and after a change, over each interface; none with palette=0."""
    keys = tuple(k for k in (VIDEO_WIFI, VIDEO_WIRED) if k in rig.keys)
    rig.stop_all()
    start_and_check(rig, [(key, {"palette": 1}) for key in keys])
    mark = rig.mark()
    if level.deep:
        rig.bench.sleep(2.2 * PALETTE_PERIOD_S)     # two periods, so that the spacing is seen
    for key in keys if level.deep else ():
        times = [t for t, d in rig.sink_of(rig.model[key]).since(mark) if sb.sr.is_palette_datagram(d)]
        sb.expect(2 <= len(times) <= 4, f"{sb.NAMES[key]}: {len(times)} palette packets in 2.2 s")
        gaps = [b - a for a, b in pairwise(times)]
        sb.expect(all(0.8 <= g <= 1.3 for g in gaps), f"{sb.NAMES[key]}: palette packets {gaps} s apart")
    try:
        colour = (10, 20, 30)
        mark = rig.mark()
        with rig.with_colour(1, colour):
            for key in keys:
                sink = rig.sink_of(rig.model[key])
                rig.bench.wait(lambda s=sink: any(sb.sr.is_palette_datagram(d) and bytes(colour) in d
                                                  for d in s.datagrams(mark)), 0.5 * PALETTE_PERIOD_S,
                               f"the new colour in a palette packet of {sb.NAMES[key]}")
    except sb.Unsupported as exc:
        rig.skips.append(("a changed colour in the palette packets", str(exc)))
    start_and_check(rig, [(key, {"palette": 0}) for key in keys])
    mark = rig.mark()
    rig.bench.sleep(1.2 * PALETTE_PERIOD_S)     # longer than the period: none means none
    for key in keys:
        sink = rig.sink_of(rig.model[key])
        sb.expect(not any(sb.sr.is_palette_datagram(d) for d in sink.datagrams(rig.since(mark))),
                  f"{sb.NAMES[key]}: palette packets after a start with palette=0")
    rig.stop_all()


def pairs_of_streams(rig: sb.Rig, level: sb.Level) -> None:
    """An option of one stream does not change another. Sound x palette x frame_interval x Ethernet."""
    if not rig.wifi:
        return
    six = [options_of(channel_mode=c, sample_rate=r) for c, r in product(CHANNELS[1:], RATES[1:])]
    if level.deep:
        rows = list(product(range(6), (0, 1), (1, 2), (False, True)))
    else:   # every value and every pair of values of two factors
        # Sound beside video is in every_value and in the starts above; these rows add Ethernet on and off.
        rows = [(0, 0, 1, True), (3, 1, 2, False), (4, 0, 2, True), (5, 1, 1, False)]
    rig.stop_all()
    # One stream starts again while the other one is left alone.
    start_and_check(rig, [(VIDEO_WIFI, {"palette": 1, "frame_interval": 2})])
    for sound in six if level.deep else six[1::2]:
        start_and_check(rig, [(AUDIO_WIFI, sound)])
    for video in ({}, {"frame_interval": 3}, {"palette": 1}):
        start_and_check(rig, [(VIDEO_WIFI, video)])
    rig.stop_all()
    last: dict = {}
    for sound, palette, interval, wired in rows:
        wanted = {AUDIO_WIFI: six[sound], VIDEO_WIFI: {"palette": palette, "frame_interval": interval}}
        starts = [(key, options) for key, options in wanted.items() if last.get(key) != options]
        mark = rig.mark()
        if wired != ((AUDIO_WIRED, ()) in last.items()):
            for key in (VIDEO_WIRED, AUDIO_WIRED):
                if wired:
                    starts.append((key, {}))
                else:
                    rig.stop(*key)
        last = dict(wanted)
        if wired:
            last[AUDIO_WIRED] = ()
        if starts:
            start_and_check(rig, starts, equal=wired)
        else:
            rig.check_streams(mark)
    detail(f"{len(rows)} combinations of the two Wi-Fi streams with Ethernet on and off")
    rig.stop_all()


def changes_while_running(rig: sb.Rig, level: sb.Level) -> None:
    """A new start with other options: they apply from number 0 and nothing with the old ones follows."""
    if not rig.wifi:
        return
    rig.stop_all()
    six = [options_of(channel_mode=c, sample_rate=r) for c, r in product(CHANNELS[1:], RATES[1:])]
    if level.deep:      # an Eulerian circuit of the complete directed graph: all 30 changes
        unused = {a: [b for b in range(6) if b != a] for a in range(6)}
        stack, order = [0], []
        while stack:
            if unused[stack[-1]]:
                stack.append(unused[stack[-1]].pop())
            else:
                order.append(stack.pop())
        order.reverse()
    else:
        order = [0, 1, 2, 3, 4, 5, 0]
    start_and_check(rig, [(AUDIO_WIRED, {}), (AUDIO_WIFI, six[order[0]])])
    for setting in order[1:]:
        start_and_check(rig, [(AUDIO_WIFI, six[setting])], equal=True)
    videos = [{}, {"palette": 1}, {"frame_interval": 2}, {"frame_interval": 3, "palette": 1}]
    pairs = [(a, b) for a in videos for b in videos if a != b] if level.deep else list(pairwise([*videos, videos[0]]))
    for old, new in pairs:
        if level.deep:
            start_and_check(rig, [(VIDEO_WIFI, old)])
        start_and_check(rig, [(VIDEO_WIFI, new)], pictures=3)
    detail(f"{len(order) - 1} changes of the sound setting, {len(pairs)} of the video setting")
    rig.stop_all()


def refusal(rig: sb.Rig, stream: str, command: str, query: str, status: int, text: str) -> None:
    path = f"/v1/streams/{stream}:{command}" + (f"?{query}" if query else "")
    code, _, body = rig.bench.request("PUT", path, timeout=ws.STREAM_TIMEOUT_SECONDS)
    errors = json.loads(body).get("errors", []) if body.startswith(b"{") else []
    sb.expect(code == status and text in errors, f"{path} answered HTTP {code} {errors}, expected {status} {text!r}")
    rig.check_list()


def refused_calls(rig: sb.Rig, level: sb.Level) -> None:
    good = f"ip={rig.bench.receiver}:11999"
    other = rig.sink("refused", sb.ETHERNET)
    rig.stop_all()
    for running_first in (False, True) if level.deep else (True,):
        mark = rig.mark()
        if running_first:
            for key in rig.keys:
                rig.start(*key)
            rig.check_streams(mark, rig.keys)
            mark = rig.mark()
        for stream, command, extra, text in REFUSED:
            if not rig.wifi and command == "start_wifi":
                continue
            query = "" if extra is None else "&".join(filter(None, (good, extra)))
            refusal(rig, stream, command, query, 400, text)
        rig.check_streams(mark)     # unchanged: the numbers go on, and what is off stays silent
    refusal(rig, "sound", "start", f"ip={other.address}", 404, "Unrecognized stream name 'sound'")
    rig.stop_all()
    detail(f"{len(REFUSED)} refused calls, with streams off and on")


def subnet_broadcast(rig: sb.Rig) -> str | None:
    """The broadcast address of the subnet of this computer, after the netmask the device reports."""
    mask = rig.bench.netmask(rig.bench.receiver) if rig.wifi else None
    if mask:
        network = ipaddress.ip_network(f"{rig.bench.receiver}/{mask}", strict=False)
        if network.prefixlen < 31:
            return str(network.broadcast_address)
    if rig.wifi:
        rig.skips.append(("the broadcast address of the subnet is refused",
                          "the device reports no netmask for the subnet of this computer"))
    return None


def destinations_refused(rig: sb.Rig, subnet: str | None) -> list[tuple]:
    """(command, ip as it goes into the query, status, error text)."""
    host = rig.bench.receiver
    cases = []
    for command in ("start_wifi", "start") if rig.wifi else ("start",):
        cases += [(command, ip, 400, "Invalid Parameter")
                  for ip in ("", ":11000", f"{host}:", f"{host}:0", f"{host}:65536", f"{host}:text", "x" * 120)]
        cases += [(command, "no-stream-receiver.invalid", 404, "Network Host Resolve Error"),
                  (command, quote("a b;c"), 404, "Network Host Resolve Error")]
    if rig.wifi:
        single = "A WiFi stream needs a single host, not a multicast group or broadcast"
        cases += [("start_wifi", "239.0.1.64", 400, single), ("start_wifi", "224.0.0.1:11000", 400, single),
                  ("start_wifi", "255.255.255.255", 400, single), ("start_wifi", "0.0.0.0", 400, single)]
        if subnet:
            cases.append(("start_wifi", subnet, 400, single))
    return cases


def destinations(rig: sb.Rig, level: sb.Level) -> None:
    """Every form of `ip`: with and without a port, a name, the default port, and what is refused."""
    rig.stop_all()
    wanted = (AUDIO_WIFI, VIDEO_WIFI, AUDIO_WIRED) if level.deep else (AUDIO_WIFI, AUDIO_WIRED)
    keys = [k for k in wanted if k in rig.keys]
    for key in keys:
        stream, interface = key
        command = "start_wifi" if interface == sb.WIFI else "start"
        port = sb.DEFAULT_PORT[stream]
        sink = rig.sink(("default", key), interface, port=port)
        forms = [sink.address.rsplit(":", 1)[0]]
        for form in forms:
            mark = rig.mark()
            code, text = rig.bench.call(stream, command, ip=form)
            sb.expect(code == 200, f"{stream}:{command} ip={form!r} answered HTTP {code}: {text[:120]}")
            rig.started(sb.Running(stream, interface, sink.address))
            try:
                rig.check_streams(mark, (key,))
            except sb.Failure as exc:
                raise sb.Failure(f"{stream}:{command} ip={form!r}: {exc}") from None
        rig.stop(*key)
    subnet = subnet_broadcast(rig)
    for running_first in (False, True) if level.deep else (True,):
        mark = rig.mark()
        if running_first:
            for key in rig.keys:
                rig.start(*key)
            rig.check_streams(mark, rig.keys)
            mark = rig.mark()
        for command, ip, status, text in destinations_refused(rig, subnet):
            for stream in (sb.VIDEO, sb.AUDIO):
                refusal(rig, stream, command, f"ip={ip}", status, text)
        # The device does not answer its own ARP question: measured on two devices.
        for entry in rig.bench.listed():
            if entry["interface"] == sb.WIFI and entry["stream"] == sb.AUDIO:
                refusal(rig, sb.AUDIO, "start_wifi", f"ip={entry['source_ip']}", 404, "Network Host Resolve Error")
        for stream in (sb.VIDEO, sb.AUDIO):
            for command in ("start", "start_wifi") if rig.wifi else ("start",):
                refusal(rig, stream, command, "", 400, f"Function {command} requires parameter ip")
                refusal(rig, stream, command, f"IP={rig.bench.receiver}", 400,
                        f"Function {command} does not have parameter IP")
        rig.check_streams(mark)
    rig.stop_all()


def host_names(rig: sb.Rig, level: sb.Level) -> None:
    """A start to this computer by its name, with and without a port."""
    rig.stop_all()
    name = rig.bench.name_of_receiver
    key = AUDIO_WIFI if rig.wifi else AUDIO_WIRED
    if key == AUDIO_WIRED or not name:
        rig.skips.append(("a start to a host name", "needs a Wi-Fi stream and a name of this computer"))
        return
    port = sb.DEFAULT_PORT[sb.AUDIO]
    sink = rig.sink(("default", key), sb.WIFI, port=port)
    for form in (name, f"{name}:{port}"):
        mark = rig.mark()
        code, text = rig.bench.call(sb.AUDIO, "start_wifi", ip=form)
        if code == 404 and not rig.bench.name_given:
            rig.skips.append(("a start to a host name",
                              "the device does not resolve this computer's host name; pass --receiver-name"))
            return
        sb.expect(code == 200, f"audio:start_wifi ip=<host name> answered HTTP {code}: {text[:120]}")
        rig.started(sb.Running(*key, sink.address))
        rig.check_streams(mark, (key,))
    rig.stop_all()


CASES = (
    ("every value of the Wi-Fi start options", every_value, {"wifi"}),
    ("palette of a wired start, and starts without options", wired_options, set()),
    ("palette packets once a second and after a change", palette_packets, set()),
    ("options of one stream beside the options of another", pairs_of_streams, {"wifi"}),
    ("a new start with other options on a running stream", changes_while_running, {"wifi"}),
    ("refused options, with the stream off and on", refused_calls, set()),
    ("every form of ip, and the refused ones", destinations, set()),
    ("a start to a host name", host_names, set()),
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), uci=True, argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
