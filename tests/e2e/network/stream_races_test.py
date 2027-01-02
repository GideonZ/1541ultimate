#!/usr/bin/env python3
"""E2E: what a hostile client does to the streams and screenshots.

Clients that start and stop the same stream at once, screenshots while streams
start, stop and the video standard changes, clients that abandon a screenshot,
reset, pause and the menu during streams, receivers that are gone or never were,
fast restarts of the Wi-Fi video, a time limit that ends beside Wi-Fi streams and
the debug stream beside them. Every case ends with everything off, an empty list,
silence and an answering device.

    ./run-tests --suite stream-races u64
"""

import argparse
import json
import sys
import threading
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_races_test"
BUDGETS = {"standard": 39.0, "deep": 130.0}
# software/infra/subsys.h
BUSY = "The WiFi stream hardware has not released its buffer yet"
CONTENDED = {(sb.VIDEO, sb.WIFI): ({}, {"frame_interval": 2}, {"palette": 1}),
             (sb.AUDIO, sb.WIFI): ({}, {"channel_mode": "mono"}, {"sample_rate": 24000}),
             (sb.VIDEO, sb.ETHERNET): ({}, {"palette": 1}), (sb.AUDIO, sb.ETHERNET): ({},)}
NAME_THAT_DOES_NOT_EXIST = "no-stream-receiver.invalid"
OUTSIDE_THE_SUBNET = "198.51.100.7:11009"     # a documentation address: nothing answers there
LIMIT_TICKS = 300                             # 1.5 s at 200 ticks a second


def both_wifi(rig: sb.Rig) -> tuple:
    return tuple(k for k in rig.keys if k[1] == sb.WIFI) or rig.keys


def start_all(rig: sb.Rig, keys: tuple) -> None:
    mark = rig.mark()
    for key in keys:
        rig.start(*key)
    rig.check(mark, touched=keys)


def finish(rig: sb.Rig, heap: int | None, what: str) -> None:
    rig.healthy()
    rig.heap_back(heap, what)


def contention(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: startWifiStream stops and starts under wifi_lock, but the list is written in a critical
    section of its own (data_streamer.cc); calculate_udp_headers for Ethernet has no lock at all."""
    rounds, clients = (20, 4) if level.deep else (3, 3)
    heap = rig.bench.heap()
    for key in rig.keys if level.deep else rig.keys[:3]:     # Ethernet sound has no option to race for
        stream, interface = key
        suffix = "_wifi" if interface == sb.WIFI else ""
        sink = rig.sink(key)
        options = CONTENDED[key]

        def client(index: int, key=key, suffix=suffix, sink=sink, options=options):
            def run() -> None:
                for n in range(rounds):
                    if interface == sb.ETHERNET and index == 0:
                        # The DMA service has a task of its own, so this one does race the REST calls.
                        rig.bench.dma(key[0], n % 3 != 2, sink.address)
                        continue
                    if (index + n) % 3 == 2:
                        code, text = rig.bench.call(key[0], "stop" + suffix)
                    else:
                        code, text = rig.bench.call(key[0], "start" + suffix, ip=sink.address,
                                                    **options[(index + n) % len(options)])
                    sb.expect(code == 200 or BUSY in text, f"HTTP {code}: {text[:120]}")
            return run

        mark = rig.mark()
        sb.parallel([client(i) for i in range(clients)])
        entries = [e for e in rig.bench.listed() if (e["stream"], e["interface"]) == key]
        sb.expect(len(entries) <= 1, f"{sb.NAMES[key]} is listed {len(entries)} times")
        rig.stopped(stream, interface)
        if entries:
            allowed = [sb.Running(stream, interface, sink.address, tuple(o.items())) for o in options]
            got = {k: v for k, v in entries[0].items() if k not in ("source_ip", "stops_in_ms")}
            winner = [r for r in allowed if r.entry() == got]
            sb.expect(winner, f"{sb.NAMES[key]}: the list has {got}, which no client asked for")
            rig.started(winner[0])
        rig.done()          # packets of an earlier start show nothing about the one that won
        fresh = (key,)
        if interface == sb.ETHERNET:    # its numbers do not show where a stream began
            rig.bench.sleep(sb.DRAIN_S)
            mark, fresh = rig.mark(), ()
        rig.check(mark, touched=fresh, shot=False)      # the packets agree with the list, whoever won
        rig.stop(stream, interface)
    finish(rig, heap, "after clients that start and stop at once")


def video_against_debug(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: a video start over REST and a debug start over DMA each end the other after its own commit
    (data_streamer.cc, startStream and stopWiredStream), and then neither runs."""
    video, debug = rig.sink((sb.VIDEO, sb.ETHERNET)), rig.sink((sb.DEBUG, sb.ETHERNET))
    for _ in range(10 if level.deep else 2):
        rig.stop_all()
        rig.start(sb.DEBUG, sb.ETHERNET)

        def rest() -> None:
            code, text = rig.bench.call(sb.VIDEO, "start", ip=video.address)
            sb.expect(code == 200, f"video:start answered HTTP {code}: {text[:120]}")

        sb.parallel([rest, lambda: rig.bench.dma(sb.DEBUG, True, debug.address)])
        running = [e["stream"] for e in rig.bench.listed() if e["interface"] == sb.ETHERNET]
        sb.expect(running in ([sb.VIDEO], [sb.DEBUG]), f"after both starts the list has {running}")
        rig.stopped(sb.DEBUG, sb.ETHERNET)
        stream = running[0]
        sink = video if stream == sb.VIDEO else debug
        mark = rig.mark()
        rig.started(sb.Running(stream, sb.ETHERNET, sink.address))
        rig.check(mark, shot=False)
    finish(rig, None, "")


def screenshots_during_changes(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: a grab while the standard changes returns a wrong number of lines (wifi_streamer.cc,
    screenshot), and a stream start takes the memory a screenshot needs."""
    heap = rig.bench.heap()
    done = threading.Event()
    seen = {"ok": 0, "503": 0}
    original = rig.standard

    def shooter() -> None:
        while not done.is_set():
            raw = seen["ok"] % 2 == 0
            code, body = rig.bench.screenshot(raw)
            if code != 200:
                sb.expect(code == 503 and any(t.encode() in body for t in sb.SHOT_503),
                          f"screenshot answered HTTP {code}: {body[:120]!r}")
                seen["503"] += 1
                continue
            lines, indices = sb.screenshot_picture(body, raw)
            sb.expect(sb.shift_of(indices, lines) == rig.shift, "a wrong picture during a change")
            seen["ok"] += 1

    def changes() -> None:
        try:
            other = "NTSC" if sb.MODE_FAMILY[original] == "PAL" else "PAL"
            for _ in range(3 if level.deep else 1):
                for key in rig.keys:
                    rig.start(*key)
                rig.set_standard(other)
                for key in rig.keys:
                    rig.stop(*key)
                    rig.start(*key)
                rig.set_standard(original)
                for key in rig.keys:
                    rig.stop(*key)
        finally:
            done.set()

    sb.parallel([shooter, changes])
    sb.expect(seen["ok"], "no screenshot got through")
    detail(f"{seen['ok']} screenshots and {seen['503']} answers 503 during the changes")
    finish(rig, heap, "after changes during screenshots")


def abandoned_screenshots(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: the HTTP server holds the file of an answer whose client is gone (route_machine.cc,
    resp->attachment), and four such connections are all it has (MAX_HTTP_CLIENT)."""
    count = 50 if level.deep else 3
    start_all(rig, both_wifi(rig))
    heap = rig.bench.heap()
    for kind in ("abort", "half", "slow"):
        mark = rig.mark()
        for _ in range(count if kind != "slow" or level.deep else 1):
            rig.bench.broken_screenshot(kind)
        rig.check(mark)
        rig.heap_back(heap, f"{count} screenshots abandoned by '{kind}'")
    finish(rig, None, "")


def machine_actions(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: a reset or a stopped machine ends the FPGA's grab or the sound source, and the menu takes
    the VIC; the streams have to go on (route_machine.cc)."""
    heap = rig.bench.heap()
    start_all(rig, rig.keys)
    for label, action in (("reset", rig.bench.reset), ("pause", lambda: rig.bench.machine("pause")),
                          ("resume", lambda: rig.bench.machine("resume")),
                          ("menu open", lambda: rig.bench.machine("menu_button")),
                          ("menu closed", lambda: rig.bench.machine("menu_button"))):
        mark = rig.mark()
        action()
        try:
            rig.check_streams(mark)
            if rig.shots:
                code, body = rig.bench.screenshot(True)
                sb.expect(code == 200, f"screenshot answered HTTP {code}")
                sb.screenshot_picture(body, True)
        except sb.Failure as exc:
            raise sb.Failure(f"after {label}: {exc}") from None
    mark = rig.mark()
    rig.bench.fixture()
    rig.shift = 0
    rig.check(mark)
    finish(rig, heap, "after reset, pause and menu")


def gone_receivers(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: resolveDestination waits a second for an ARP answer in the caller's context
    (data_streamer.cc), and an ICMP answer to a stream could reach a socket the firmware uses."""
    heap = rig.bench.heap()
    victim = both_wifi(rig)[0]
    others = tuple(k for k in rig.keys if k != victim)
    stream, interface = victim
    command = "start_wifi" if interface == sb.WIFI else "start"
    code, text = rig.bench.call(stream, command, ip=f"{rig.bench.receiver}:9")
    sb.expect(code == 200, f"a start to a closed port answered HTTP {code}: {text[:120]}")
    mark = rig.mark()
    for key in others:
        rig.start(*key)
    rig.started(sb.Running(stream, interface, f"{rig.bench.receiver}:9"))
    rig.sinks["closed"] = sb.Sink(f"{rig.bench.receiver}:9", sb.WIFI)
    rig.check_list()
    del rig.model[victim]
    rig.stop(stream, interface)
    rig.check(mark, touched=others)
    for key in others:
        mark = rig.mark()
        rig.stop(*key)
        rig.start(*key)
        rig.check(mark, touched=(key,), shot=False)
    for where, allowed in ((NAME_THAT_DOES_NOT_EXIST, (404,)), (OUTSIDE_THE_SUBNET, (200, 404))):
        for key in (victim, others[0]) if level.deep else (victim,):
            name, iface = key
            mark = rig.mark()
            code, text = rig.bench.call(name, "start_wifi" if iface == sb.WIFI else "start", ip=where)
            sb.expect(code in allowed, f"a start to {where} answered HTTP {code}: {text[:120]}")
            if code == 200:     # sent to the gateway: stop it again
                rig.stop(name, iface)
                rig.check(mark, shot=False)
                mark = rig.mark()
                rig.start(name, iface)
                rig.check(mark, touched=(key,), shot=False) if key in others else rig.stop(name, iface)
            else:
                rig.check(mark, shot=False)     # what ran goes on unchanged
    del rig.sinks["closed"]
    finish(rig, heap, "after receivers that are gone")


def fast_restarts(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: each start allocates a 320 KB ring that is freed only once the gateware lets go of it
    (wifi_streamer.cc, release_video_ring)."""
    if not rig.wifi:
        return
    heap = rig.bench.heap()
    sink = rig.sink((sb.VIDEO, sb.WIFI))
    busy = 0
    for _ in range(50 if level.deep else 6):
        code, text = rig.bench.call(sb.VIDEO, "start_wifi", ip=sink.address)
        sb.expect(code == 200 or (code == 503 and BUSY in text), f"start answered HTTP {code}: {text[:120]}")
        busy += code == 503
        if rig.shots:
            code, body = rig.bench.screenshot(True)
            sb.expect(code == 200 or any(t.encode() in body for t in sb.SHOT_503),
                      f"screenshot answered HTTP {code}: {body[:120]!r}")
        code, text = rig.bench.call(sb.VIDEO, "stop_wifi")
        sb.expect(code == 200, f"stop answered HTTP {code}: {text[:120]}")
    mark = rig.mark()
    rig.start(sb.VIDEO, sb.WIFI)
    rig.check(mark, touched=((sb.VIDEO, sb.WIFI),))
    detail(f"{busy} starts answered that the ring was still in use")
    finish(rig, heap, "after fast restarts")


def time_limit_and_debug(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: S_timer clears the stream of its number (data_streamer.cc), and the debug stream shares
    the enable register of the Ethernet streams."""
    heap = rig.bench.heap()
    wifi = tuple(k for k in rig.keys if k[1] == sb.WIFI)
    start_all(rig, wifi) if wifi else None
    mark = rig.mark()
    for stream in (sb.VIDEO, sb.AUDIO):
        sink = rig.sink((stream, sb.ETHERNET))
        rig.bench.dma(stream, True, sink.address, LIMIT_TICKS)
        rig.started(sb.Running(stream, sb.ETHERNET, sink.address, origin="dma", limited=True))
    rig.check_list()
    sink = rig.sink((sb.AUDIO, sb.ETHERNET))
    rig.start(sb.AUDIO, sb.ETHERNET, sink=sink)    # a start without a limit, while the one before still counts
    rig.bench.sleep(LIMIT_TICKS / 200 + sb.DRAIN_S)
    rig.stopped(sb.VIDEO, sb.ETHERNET)             # the video ran into its limit, the sound goes on
    rig.check(rig.mark(), shot=False)
    debug = rig.sink((sb.DEBUG, sb.ETHERNET))
    mark = rig.mark()
    rig.start(sb.DEBUG, sb.ETHERNET, sink=debug)    # video and debug share hardware: one ends the other
    rig.check(mark, touched=((sb.DEBUG, sb.ETHERNET),))
    code, _ = rig.bench.call(sb.VIDEO, "start", ip="no-stream-receiver.invalid")
    sb.expect(code == 404, f"a start to an unknown host answered HTTP {code}")
    rig.check_list()                      # a start that fails leaves debug running
    mark = rig.mark()
    rig.start(sb.VIDEO, sb.ETHERNET)
    rig.check(mark, touched=((sb.VIDEO, sb.ETHERNET),))
    finish(rig, heap, "after a time limit and the debug stream")


def wrong_screenshot_requests(rig: sb.Rig, level: sb.Level) -> None:
    """Could break: a refused format leaves the screenshot lock or a buffer behind (route_machine.cc)."""
    start_all(rig, both_wifi(rig))
    heap = rig.bench.heap()
    mark = rig.mark()
    for bad in ("PNG", "bmp", "", "raw%00"):
        code, _, body = rig.bench.request("GET", f"{sb.SCREENSHOT}?format={bad}")
        wanted = 200 if bad == "raw%00" else 400    # url_decode ends the value at the zero byte
        sb.expect(code == wanted, f"format={bad!r} answered HTTP {code}: {body[:80]!r}")
        if code == 400:
            sb.expect(json.loads(body)["errors"] == ["Format must be png or raw"], f"errors {body!r}")
    rig.check(mark)
    finish(rig, heap, "after refused screenshots")


CASES = (
    ("clients start and stop the same stream at once", contention, set()),
    ("a video start over REST beside a debug start over DMA", video_against_debug, set()),
    ("screenshots while streams start and stop and PAL and NTSC change", screenshots_during_changes, {"shots"}),
    ("clients that abandon a screenshot", abandoned_screenshots, {"shots"}),
    ("reset, pause and the menu during streams", machine_actions, set()),
    ("receivers that are gone or never were", gone_receivers, set()),
    ("fast restarts of the Wi-Fi video with a screenshot in between", fast_restarts, {"wifi"}),
    ("a time limit that ends beside Wi-Fi streams, and the debug stream", time_limit_and_debug, set()),
    ("screenshot formats that are refused, during streams", wrong_screenshot_requests, {"shots"}),
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
