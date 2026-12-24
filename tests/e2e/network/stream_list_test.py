#!/usr/bin/env python3
"""E2E: GET /v1/streams lists exactly the streams that are running.

Every check compares whole entries, so a missing, extra or wrong field fails.
Over Ethernet: each stream to a host and to a multicast group, the palette option, a
start over DMA with a time limit, the bus modes of the debug stream, the pairs
of streams that exclude each other, and starts that fail. Over WiFi: every
option of both streams, a second start to another receiver, both interfaces at
once, and an entry sent back to `start_wifi`. The reported source address is
compared with the sender of the packets.

The WiFi checks are skipped, with the reason, on a device that cannot stream
over WiFi.

    ./run-tests --suite stream-list u64
"""

import argparse
import sys
import time
from itertools import pairwise
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402
sys.path.insert(0, bootstrap.directory("e2e", "lib"))
sys.path.insert(0, bootstrap.directory("e2e", "network"))
sys.path.insert(0, bootstrap.directory("soak", "network"))

import machine as machine_lib  # noqa: E402
import targets  # noqa: E402
import wifi_stream as ws  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_skip, check_start, detail,  # noqa: E402
                    format_exception, suite_fail, suite_ok, suite_skip,
                    teardown_step)
from stream_routing_test import control, receiver  # noqa: E402
from stream_wired_link_test import standard_groups  # noqa: E402

SUITE = "stream_list_test"

WIRED = ("video", "audio", "debug")
WIFI = ("video", "audio")
PORTS = {"video": 11000, "audio": 11001, "debug": 11002}
# What a stream over Ethernet always sends.
WIRED_FORMAT = {"video": {"encoding": "raw", "frame_interval": 1, "palette": 0},
                "audio": {"encoding": "pcm", "sample_rate": 48000, "channel_mode": "stereo"}}
# What `start_wifi` sends without options.
WIFI_FORMAT = {"video": {"encoding": "context", "frame_interval": 1, "palette": 0},
               "audio": {"encoding": "rice", "sample_rate": 48000, "channel_mode": "auto"}}
# The fields of an entry that `start_wifi` takes as options.
WIFI_OPTIONS = {"video": ("ip", "frame_interval", "palette"),
                "audio": ("ip", "channel_mode", "sample_rate")}
# Starts that answer 400 and leave a running stream as it is.
WIFI_REFUSED = {"video": ({"channel_mode": "mono"}, {"sample_rate": 48000}),
                "audio": ({"channel_mode": ""}, {"channel_mode": "left"}, {"sample_rate": 44100})}
# FreeRTOSConfig.h defines 200 ticks/second.
LIMIT_TICKS, LIMIT_MS = 600, 3000


class Bench:
    """The device, this host, and the addresses the device sends from."""

    def __init__(self, api: UltimateApi, local: str, group: str) -> None:
        self.api = api
        self.local = local
        self.group = group
        self.source: dict[str, str] = {}

    def entry(self, stream: str, interface: str, ip: str, **changed: object) -> dict:
        formats = WIRED_FORMAT if interface == "ethernet" else WIFI_FORMAT
        return {"stream": stream, "interface": interface, "source_ip": self.source[interface],
                "ip": ip, "stops_in_ms": 0, **formats.get(stream, {}), **changed}

    def expect(self, *entries: dict) -> None:
        running = self.api.streams.running()
        if running != list(entries):
            raise Failure(f"the device lists {running}, expected {list(entries)}")

    def stop_all(self) -> None:
        for stream in WIRED:
            self.api.streams.stop(stream)
        for stream in WIFI:
            ws.stop_stream(self.api, stream)

    def learn_source(self, interface: str) -> str:
        """Start audio on `interface` and take the sender of its packets as the source address."""
        sock, port = receiver(None)
        try:
            if interface == "wifi":
                ws.start_wifi(self.api, "audio", f"{self.local}:{port}")
            else:
                self.api.streams.start("audio", ip=f"{self.local}:{port}")
            sock.settimeout(4.0)
            try:
                self.source[interface] = sock.recvfrom(2048)[1][0]
            except TimeoutError:
                raise Failure(f"no audio packet over {interface}") from None
            self.expect(self.entry("audio", interface, f"{self.local}:{port}"))
            return self.source[interface]
        finally:
            sock.close()
            self.stop_all()


def wired_streams(bench: Bench) -> None:
    api = bench.api
    with check("nothing is listed when nothing runs"):
        bench.stop_all()
        bench.expect()
    with check("an Ethernet stream is listed with the sender of its packets"):
        detail(f"source {bench.learn_source('ethernet')}")
        bench.expect()
    mode = {"debug": {"bus_mode": api.configs.current("Data Streams", "Debug Stream Mode")}}
    for stream in WIRED:
        with check(f"{stream} over Ethernet: to a host, to a group, on the default port, and stopped"):
            for ip, reported in ((f"{bench.local}:12345", f"{bench.local}:12345"),
                                 (f"{bench.group}:12346", f"{bench.group}:12346"),
                                 (bench.local, f"{bench.local}:{PORTS[stream]}")):
                api.streams.start(stream, ip=ip)
                bench.expect(bench.entry(stream, "ethernet", reported, **mode.get(stream, {})))
            api.streams.stop(stream)
            bench.expect()
    with check("the palette option of an Ethernet video stream"):
        for palette in (1, 0):
            api.streams.start("video", ip=bench.local, palette=palette)
            bench.expect(bench.entry("video", "ethernet", f"{bench.local}:11000", palette=palette))
        api.streams.stop("video")
    with check("video and audio run together, and debug and video replace each other"):
        video = bench.entry("video", "ethernet", f"{bench.local}:11000")
        audio = bench.entry("audio", "ethernet", f"{bench.local}:11001")
        debug = bench.entry("debug", "ethernet", f"{bench.local}:11002", **mode["debug"])
        api.streams.start("debug", ip=bench.local)
        api.streams.start("audio", ip=bench.local)
        bench.expect(audio, debug)
        api.streams.start("video", ip=bench.local)
        bench.expect(video, audio)
        control(api, "DMA", "debug", "start", bench.local)
        bench.expect(audio, debug)
        bench.stop_all()
        bench.expect()
    with check("a start that fails changes nothing"):
        api.streams.start("audio", ip=bench.local)
        for ip in (f"{bench.local}:0", "no-stream-receiver.invalid"):
            code, _ = ws.call_stream(api, "audio", "start", ip=ip)
            if code == 200:
                raise Failure(f"audio:start to {ip} was accepted")
        bench.expect(audio)
        api.streams.stop("audio")


def time_limit(bench: Bench) -> None:
    for stream in WIRED:
        with check(f"{stream}: a start over DMA with a time limit counts down and disappears"):
            begun = time.monotonic()
            control(bench.api, "DMA", stream, "start", f"{bench.local}:{PORTS[stream]}", ticks=LIMIT_TICKS)
            seen: list[int] = []
            while (running := bench.api.streams.running()):
                if len(running) != 1 or running[0]["stream"] != stream:
                    raise Failure(f"the device lists {running}")
                seen.append(running[0]["stops_in_ms"])
                if time.monotonic() - begun > 2 * LIMIT_MS / 1000:
                    raise Failure(f"still listed after {2 * LIMIT_MS} ms with {seen[-1]} ms left")
                time.sleep(0.2)
            elapsed = 1000 * (time.monotonic() - begun)
            detail(f"{len(seen)} readings from {seen[0] if seen else None} to {seen[-1] if seen else None} ms, "
                   f"gone after {elapsed:.0f} ms")
            # The timer task clears the stream a moment after the timer ends, so a last reading of 0 is possible.
            counted = seen[:-1] if seen and seen[-1] == 0 else seen
            if len(counted) < 5 or any(a <= b for a, b in pairwise(counted)):
                raise Failure(f"the time left does not fall: {seen}")
            if not (LIMIT_MS / 2 < counted[0] <= LIMIT_MS and counted[-1] > 0):
                raise Failure(f"the time left is not within the limit of {LIMIT_MS} ms: {seen}")
            if elapsed < LIMIT_MS - 100:
                raise Failure(f"the stream ended after {elapsed:.0f} ms, before its limit")


def bus_modes(bench: Bench) -> None:
    api = bench.api
    item = api.configs.item("Data Streams", "Debug Stream Mode")
    original, values = str(item["current"]), list(item["values"])
    ip = f"{bench.local}:11002"
    try:
        with check(f"the bus mode of the debug stream: {', '.join(values)}"):
            for mode in values:
                api.configs.set("Data Streams", "Debug Stream Mode", mode)
                api.streams.start("debug", ip=ip)
                bench.expect(bench.entry("debug", "ethernet", ip, bus_mode=mode))
        with check("a change of the bus mode setting leaves the running stream as it is"):
            api.configs.set("Data Streams", "Debug Stream Mode", values[0])
            bench.expect(bench.entry("debug", "ethernet", ip, bus_mode=values[-1]))
    finally:
        teardown_step("stop debug", lambda: api.streams.stop("debug"))
        teardown_step("restore debug mode",
                      lambda: api.configs.set("Data Streams", "Debug Stream Mode", original))


def wifi_streams(bench: Bench) -> None:
    api = bench.api
    with check("a WiFi stream is listed with the sender of its packets"):
        detail(f"source {bench.learn_source('wifi')}")
        bench.expect()
    ip = {stream: f"{bench.local}:{PORTS[stream]}" for stream in PORTS}
    options = {"video": ({}, {"frame_interval": 255}, {"palette": 1}, {"frame_interval": 3, "palette": 1}),
               "audio": [given for _, given in ws.sound_options()]}
    for stream in WIFI:
        with check(f"{stream} over WiFi: every option, another receiver, and stopped"):
            for given in options[stream]:
                ws.start_wifi(api, stream, bench.local, **given)
                bench.expect(bench.entry(stream, "wifi", ip[stream], **given))
            ws.start_wifi(api, stream, f"{bench.local}:12345")
            bench.expect(bench.entry(stream, "wifi", f"{bench.local}:12345"))
            for given in WIFI_REFUSED[stream]:
                code, _ = ws.call_stream(api, stream, "start_wifi", ip=ip[stream], **given)
                if code != 400:
                    raise Failure(f"{stream}:start_wifi {given} answered HTTP {code}, expected 400")
            bench.expect(bench.entry(stream, "wifi", f"{bench.local}:12345"))
            ws.stop_stream(api, stream)
            bench.expect()
    with check("both interfaces at once are listed in order, and a stop removes one entry"):
        for stream in reversed(WIFI):
            ws.start_wifi(api, stream, bench.local)
            api.streams.start(stream, ip=f"{bench.group}:{PORTS[stream]}")
        entries = [bench.entry(stream, interface, ip[stream] if interface == "wifi"
                               else f"{bench.group}:{PORTS[stream]}")
                   for stream in WIFI for interface in ("ethernet", "wifi")]
        bench.expect(*entries)
        while entries:
            gone = entries.pop(0)
            ws.stop_stream(api, gone["stream"], gone["interface"] == "wifi")
            bench.expect(*entries)
    with check("a listed WiFi stream can be started again from its entry"):
        ws.start_wifi(api, "video", bench.local, frame_interval=2, palette=1)
        ws.start_wifi(api, "audio", bench.local, channel_mode="stereo", sample_rate=24000)
        listed = api.streams.running()
        bench.stop_all()
        bench.expect()
        for entry in listed:
            given = {name: entry[name] for name in WIFI_OPTIONS[entry["stream"]]}
            ws.start_wifi(api, entry["stream"], given.pop("ip"), **given)
        bench.expect(*listed)
        bench.stop_all()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_device_arguments(parser)
    parser.add_argument("--receiver", default=None, help="this host's address as the device sees it")
    args = parser.parse_args()

    target = targets.resolve(args.host)
    api = UltimateApi(args.host, args.password or None, args.timeout)
    info = api.info()
    machine = machine_lib.identify(target.device, lambda: (str(info.product),
                                                           str(info.firmware_version)))
    if not machine.has_data_streams:
        suite_skip(SUITE, f"{machine.described} has no data streams")
        return 0
    code, _, body = api.rest.request("GET", "/v1/streams")
    if code == 404 and not body.strip():
        suite_skip(SUITE, "the firmware has no GET /v1/streams")
        return 0

    failure = ""
    # Leave the standard streams as they were found, for a recorder.
    groups = {f"{group}:{port}": name for name, (group, port) in standard_groups(target).items()}
    before = [entry for entry in api.streams.running()
              if entry["interface"] == "ethernet" and entry["ip"] in groups]
    bench = Bench(api, ws.receiver_address(api, args.receiver), target.video_group)
    try:
        wired_streams(bench)
        time_limit(bench)
        bus_modes(bench)
        try:
            ws.require_wifi(api, bench.local)
        except ws.Unsupported as exc:
            check_start("WiFi streams")
            check_skip(str(exc))
        else:
            wifi_streams(bench)
    except Failure as exc:
        failure = str(exc)
    except Exception as exc:  # noqa: BLE001
        failure = format_exception(exc)
    finally:
        teardown_step("stop every stream", bench.stop_all)
        for entry in before:
            teardown_step(f"restart {entry['stream']}", lambda entry=entry:
                          api.streams.start(entry["stream"], ip=entry["ip"]))

    if failure:
        suite_fail(SUITE, failure)
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
