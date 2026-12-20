#!/usr/bin/env python3
"""E2E: video and audio over Wi-Fi, and the wired streams beside them.

One file, one `--case` per requirement of the Wi-Fi streaming work:

  audio       Wi-Fi audio only: 24 and 48 kHz, 16 bit and mu-law, a SID tone ladder
              decoded from the packets
  video       Wi-Fi video only: coded, uncoded, every 4th frame, a picture that flips
              colour every frame (a torn frame has two colours) and random pixels
  av          Wi-Fi audio and video together, a SID tone ladder with colour changes
  rate        pictures that compress well arrive at the frame rate of the wired stream,
              with audio and REST calls
  concurrent  Wi-Fi and Ethernet streams together, video and audio
  wired       the wired streams are as the master firmware sends them, alone and while
              Wi-Fi streams run
  options     the API: refusals, defaults, stopping on one interface or both, a change of
              video standard

Each case runs in PAL and in NTSC when the device can switch (`--standard` limits it) and
puts the System Mode setting back afterwards. A device without Wi-Fi streaming, which
answers the first `interface=wifi` start with 501 (no Wi-Fi stream block), 503 (Wi-Fi link
down) or a 4xx that names an unknown parameter, or sends the wired format for it, makes the suite
skip with the reason; it never passes. The `wired` case still runs its wired checks on such a device.

The receiver is this host. A Wi-Fi stream goes to it unicast and the device has to reach it
from its Wi-Fi interface; `--receiver` names the address when the route is not this host's
default one. A wired stream goes to a multicast group on a port of its own.

    ./run-tests --suite wifi-stream-audio u64
"""

import argparse
import sys
import time
from dataclasses import dataclass
from itertools import pairwise
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

sys.path.insert(0, bootstrap.directory("soak", "network"))

import assembler  # noqa: E402
import stream_receiver as sr  # noqa: E402
import wifi_stream as ws  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_skip, check_start, detail,  # noqa: E402
                    format_exception, suite_fail, suite_ok, suite_skip, teardown_step)
from stream_monitor import StreamKind, StreamPacketTracker  # noqa: E402

SUITE = "wifi_stream_test"

# Packet loss accepted in a short run over the Wi-Fi link.
DEFAULT_MAX_LOSS = 0.005
# Audio packets are 8 ms apart at 24 kHz. A gap this long is a stall, not jitter.
DEFAULT_MAX_AUDIO_GAP_S = 0.25
# The audio rate of the other video standard is 4% off, so the tolerance is below that.
AUDIO_RATE_TOLERANCE = 0.02
# A picture whose coded frame fits the time of one VIC frame on the link arrives at the VIC rate:
# this share of the VIC frames, counted by their numbers.
VIC_SHARE = 0.995
# The wired stream carries every VIC frame. The two rates are taken from arrival times, so they may
# differ by this share.
RATE_TOLERANCE = 0.01
RATE_SECONDS = 10.0
# The colour bars change colour every 8 pixels and code to about 16 kB a frame, more than the link
# takes in the time of one VIC frame.
BARS_FPS = 11.0
# Random pixels, and the uncoded stream, are limited by the link. This suite
# requires 5 frames a second of them, less 10% for the measurement.
MIN_FPS_LINK_BOUND = 5.0 * 0.9

# A restarted stream numbers its first packets below this.
RESTART_NEAR = 64

LADDER_SECONDS = 7.5
VIDEO_SECONDS = 4.0
SETTLE_SECONDS = 1.0

AUDIO_VARIANTS = (
    # label, start options, half rate, mu-law
    ("24 kHz 16 bit (default)", {}, True, False),
    ("24 kHz mu-law", {"encoding": "mulaw"}, True, True),
    ("48 kHz 16 bit", {"rate": 48000}, False, False),
    ("48 kHz mu-law", {"rate": 48000, "encoding": "mulaw"}, False, True),
)


@dataclass
class Context:
    api: UltimateApi
    address: str
    max_loss: float
    max_audio_gap: float
    standard: str = ""

    @property
    def lines(self) -> int:
        return ws.lines_of(self.standard)


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


# ------------------------------------------------------------------ checks --


def audio_health(ctx: Context, stats: sr.AudioStats, per_second: float, label: str) -> None:
    expect(stats.datagrams > 0, f"{label}: no packet arrived")
    expect(stats.malformed == 0, f"{label}: {stats.malformed} malformed packets: {stats.errors}")
    expect(abs(stats.packet_rate - per_second) <= AUDIO_RATE_TOLERANCE * per_second,
           f"{label}: {stats.packet_rate:.1f} packets a second, expected {per_second:.1f} "
           f"+-{AUDIO_RATE_TOLERANCE:.0%}")
    expect(stats.packet_loss <= ctx.max_loss,
           f"{label}: {stats.sequence.missing} of {stats.sequence.received + stats.sequence.missing} "
           f"packets missing ({stats.packet_loss:.2%}), limit {ctx.max_loss:.2%}")
    expect(stats.max_interarrival_s <= ctx.max_audio_gap,
           f"{label}: {stats.max_interarrival_s * 1000:.0f} ms between two packets, limit "
           f"{ctx.max_audio_gap * 1000:.0f} ms")
    detail(f"{label}: {stats.datagrams} packets, {stats.packet_rate:.1f}/s, missing "
           f"{stats.sequence.missing}, longest wait {stats.max_interarrival_s * 1000:.0f} ms, "
           f"rms {stats.rms:.0f}")


def video_health(ctx: Context, stats: sr.VideoStats, label: str, min_fps: float) -> None:
    expect(stats.frames_complete > 1, f"{label}: {stats.frames_complete} complete frames")
    expect(stats.malformed == 0, f"{label}: {stats.malformed} malformed packets: {stats.errors}")
    expect(set(stats.heights) == {ctx.lines},
           f"{label}: frame heights {dict(stats.heights)}, expected {ctx.lines} lines in {ctx.standard}")
    expect(stats.packet_loss <= ctx.max_loss,
           f"{label}: {stats.sequence.missing} packets missing ({stats.packet_loss:.2%}), "
           f"limit {ctx.max_loss:.2%}")
    expect(stats.frames_partial <= max(1, 0.02 * stats.frames_complete),
           f"{label}: {stats.frames_partial} frames lost lines ({stats.lines_lost} lines) against "
           f"{stats.frames_complete} complete ones")
    expect(stats.fps >= min_fps, f"{label}: {stats.fps:.1f} frames a second, expected at least "
                                 f"{min_fps:.1f}")
    detail(f"{label}: {stats.frames_complete} frames, {stats.fps:.1f} fps (VIC {stats.vic_rate:.1f}/s), "
           f"{stats.datagrams} packets, {sr.rate_text(stats)}, missing {stats.sequence.missing}, partial "
           f"{stats.frames_partial}, ended early {stats.frames_ended_early}, "
           f"longest gap {stats.max_frame_gap_s * 1000:.0f} ms")


def every_vic_frame(stats: sr.VideoStats, label: str) -> None:
    """Partial frames lost a packet on the link, which video_health judges. The device did send them."""
    seen = stats.frames_complete + stats.frames_partial
    span = stats.last_complete_frame - stats.first_complete_frame + 1
    expect(seen >= VIC_SHARE * span - 1,
           f"{label}: {seen} of {span} VIC frames arrived ({seen / span:.1%}), expected {VIC_SHARE:.1%}")


def static_picture(ctx: Context, receiver: sr.VideoReceiver, label: str) -> bytes:
    """Every kept frame is the colour bars picture, and they are all the same."""
    frames = receiver.frames()
    expect(len(frames) >= 2, f"{label}: {len(frames)} frames kept")
    first = frames[0].packed
    for frame in frames:
        problems = ws.bars_errors(frame.indices, ctx.lines)
        expect(not problems, f"{label}: frame {frame.number} is not the bars picture: {problems}")
        expect(frame.packed == first, f"{label}: frame {frame.number} differs from frame "
                                      f"{frames[0].number} of a static picture")
    return first


def collect(duration: float) -> None:
    time.sleep(duration)


# ------------------------------------------------------------------- audio --


def ladder_run(ctx: Context, options: dict, half: bool, mulaw: bool, with_video: bool):
    """Start the tone ladder with Wi-Fi audio (and video); the receivers, after it has played."""
    ctx.api.machine.reset(force=True)
    program = assembler.assemble(ws.LADDER_SOURCE)
    rate = ws.audio_rate(ctx.standard, half)
    colours = ws.DominantColours()
    with ws.Run(ctx.api, ctx.address) as run:
        audio = run.audio(keep_samples=int(rate * (LADDER_SECONDS + 3)), **options)
        video = None
        if with_video:
            video = run.video()
            video.on_frame = colours
        collect(0.3)
        code, _, body = ctx.api.runners.upload("run_prg", program)
        expect(code == 200, f"run_prg answered HTTP {code}: {body[:120]!r}")
        collect(LADDER_SECONDS)
        audio_stats = audio.snapshot()
        video_stats = video.snapshot() if video else None
    return audio, audio_stats, video_stats, colours


def case_audio(ctx: Context) -> None:
    for label, options, half, mulaw in AUDIO_VARIANTS:
        with check(f"{ctx.standard}: audio only, {label}"):
            audio, stats, _, _ = ladder_run(ctx, options, half, mulaw, with_video=False)
            rate = ws.audio_rate(ctx.standard, half)
            audio_health(ctx, stats, rate / sr.WIFI_AUDIO_SAMPLES, label)
            wanted = (sr.AUDIO_FORMAT_MULAW if mulaw else 0) | (0 if not half else sr.AUDIO_FORMAT_HALF_RATE)
            expect(dict(stats.formats) == {wanted: stats.formats[wanted]},
                   f"{label}: format bytes {dict(stats.formats)}, expected only {wanted:#04x}")
            expect(set(stats.packet_sizes) == {4 + (192 if mulaw else 384)},
                   f"{label}: packet sizes {dict(stats.packet_sizes)}")
            detail(ws.check_ladder(audio.samples, rate, ctx.standard))


# ------------------------------------------------------------------- video --


class FlipCollector:
    """Colour of every complete frame of the flip picture, and what was wrong with any."""

    def __init__(self) -> None:
        self.sequence: list[tuple[int, int]] = []
        self.errors: list[str] = []

    def __call__(self, frame: sr.Frame) -> None:
        try:
            self.sequence.append((frame.index, ws.flip_colour(frame.indices)))
        except Failure as exc:
            self.errors.append(f"frame {frame.number}: {exc}")


def case_video(ctx: Context) -> None:
    ws.load_fixture(ctx.api, ws.MODE_BARS)
    variants = (
        ("coded", {}, {sr.ENCODING_PACKBITS}, BARS_FPS, 1),
        ("uncoded", {"encoding": "raw"}, {sr.ENCODING_RAW}, MIN_FPS_LINK_BOUND, 1),
        ("every 4th frame", {"interval": 4}, {sr.ENCODING_PACKBITS}, BARS_FPS / 2, 4),
    )
    for label, options, encodings, min_fps, interval in variants:
        with check(f"{ctx.standard}: video only, bars picture, {label}"), \
                ws.Run(ctx.api, ctx.address) as run:
            video = run.video(**options)
            collect(SETTLE_SECONDS + VIDEO_SECONDS)
            stats = video.snapshot()
            video_health(ctx, stats, label, min_fps)
            expect(set(stats.encodings) == encodings, f"{label}: encodings {dict(stats.encodings)}")
            if encodings == {sr.ENCODING_RAW}:
                expect(set(stats.packet_sizes) == {780}, f"{label}: packet sizes {dict(stats.packet_sizes)}")
            expect(stats.min_step is not None and stats.min_step >= interval,
                   f"{label}: frame numbers {stats.min_step} apart, at most one frame in {interval}")
            static_picture(ctx, video, label)
    ws.load_fixture(ctx.api, ws.MODE_FLIP)
    with check(f"{ctx.standard}: video only, one colour per frame"), \
            ws.Run(ctx.api, ctx.address) as run:
        flips = FlipCollector()
        video = run.video()
        video.on_frame = flips
        collect(SETTLE_SECONDS + VIDEO_SECONDS)
        stats = video.snapshot()
        video_health(ctx, stats, "flip", MIN_FPS_LINK_BOUND)
        every_vic_frame(stats, "flip")
        expect(not flips.errors, f"torn frames: {flips.errors[:3]}")
        steps = [(a, b) for (ia, a), (ib, b) in zip(flips.sequence, flips.sequence[1:], strict=False)
                 if ib - ia == 1]
        expect(steps and all(a != b for a, b in steps),
               "two consecutive frames had the same colour: the stream repeats or merges frames")
        detail(f"{len(flips.sequence)} frames, {len(steps)} consecutive pairs, all alternate")
    ws.load_fixture(ctx.api, ws.MODE_NOISE)
    with check(f"{ctx.standard}: video only, random pixels"), \
            ws.Run(ctx.api, ctx.address) as run:
        video = run.video()
        collect(SETTLE_SECONDS + VIDEO_SECONDS)
        stats = video.snapshot()
        video_health(ctx, stats, "noise", MIN_FPS_LINK_BOUND)
        frames = video.frames()
        expect(len({f.packed for f in frames}) == 1, "a static noise picture changed between frames")
        detail(f"{stats.octets / stats.frames_complete:.0f} bytes a frame on the wire")


# ---------------------------------------------------------------- audio+video --


def case_av(ctx: Context) -> None:
    with check(f"{ctx.standard}: audio and video together, tone ladder"):
        audio, astats, vstats, colours = ladder_run(ctx, {}, True, False, with_video=True)
        audio_health(ctx, astats, ws.audio_rate(ctx.standard, True) / sr.WIFI_AUDIO_SAMPLES, "audio")
        video_health(ctx, vstats, "video", MIN_FPS_LINK_BOUND)
        every_vic_frame(vstats, "video")
        detail(ws.check_ladder(audio.samples, ws.audio_rate(ctx.standard, True), ctx.standard))
        expect(len(colours.colours) >= 8,
               f"the tone ladder showed {len(colours.colours)} background colours, expected 8 or more")
        detail(f"{len(colours.colours)} background colours in {vstats.frames_complete} frames")


def case_rate(ctx: Context) -> None:
    pictures = (
        ("one colour per frame", lambda: ws.load_fixture(ctx.api, ws.MODE_FLIP)),
        ("BASIC start screen", lambda: ws.show_basic_screen(ctx.api)),
        ("two rows of text at the bottom", lambda: ws.show_text_at_bottom(ctx.api, 2)),
    )
    for label, show in pictures:
        show()
        for sound, options in (("24 kHz", {}), ("48 kHz 16 bit", {"rate": 48000})):
            with check(f"{ctx.standard}: {label}, audio at {sound}: the frame rate of the wired stream"), \
                    ws.Run(ctx.api, ctx.address) as run:
                wired = run.video(wifi=False)
                run.audio(**options)
                wifi = run.video()
                end = time.monotonic() + RATE_SECONDS
                while time.monotonic() < end:
                    ctx.api.version()  # REST traffic beside the streams
                    time.sleep(0.25)
                stats, reference = wifi.snapshot(), wired.snapshot()
                video_health(ctx, stats, "Wi-Fi", MIN_FPS_LINK_BOUND)
                every_vic_frame(stats, "Wi-Fi")
                every_vic_frame(reference, "wired")
                expect(stats.fps >= (1 - RATE_TOLERANCE) * reference.fps,
                       f"Wi-Fi {stats.fps:.2f} and wired {reference.fps:.2f} frames a second")
                detail(f"Wi-Fi {stats.fps:.2f}, wired {reference.fps:.2f} frames a second, "
                       f"{stats.octets / stats.frames_complete:.0f} bytes a frame")


# ---------------------------------------------------------------- both paths --


def wired_trackers(run_receivers: dict) -> dict[str, StreamPacketTracker]:
    """Master's own checks of the wired formats, fed with every datagram."""
    trackers = {}
    for name, kind in (("wired-video", StreamKind.VIDEO), ("wired-audio", StreamKind.AUDIO)):
        if name in run_receivers:
            tracker = StreamPacketTracker(kind, logger=lambda *_: None)
            run_receivers[name].tap = tracker.note_packet
            trackers[name] = tracker
    return trackers


def tracker_clean(name: str, tracker: StreamPacketTracker, max_loss: float) -> None:
    snap = tracker.snapshot()
    expect(snap.packets_received > 0, f"{name}: no packet")
    expect(not (snap.size_errors or snap.header_errors or snap.structure_errors),
           f"{name}: size {snap.size_errors}, header {snap.header_errors}, structure "
           f"{snap.structure_errors}: {snap.last_error}")
    expect(snap.lost_packets <= max_loss * snap.packets_received,
           f"{name}: {snap.lost_packets} of {snap.packets_received} packets lost")


def start_both(ctx: Context, run: ws.Run) -> tuple:
    """Wired video and audio first, then the Wi-Fi ones, all four receivers."""
    wired_video = run.video(wifi=False)
    wired_audio = run.audio(wifi=False)
    wifi_video = run.video(wifi=True)
    wifi_audio = run.audio(wifi=True)
    return wired_video, wired_audio, wifi_video, wifi_audio


def case_concurrent(ctx: Context) -> None:
    ws.load_fixture(ctx.api, ws.MODE_BARS)
    with check(f"{ctx.standard}: Wi-Fi and Ethernet streams together"), \
            ws.Run(ctx.api, ctx.address) as run:
        # Receivers exist before their streams, so the trackers are attached after the start
        # but before any packet is judged: their first packets are the ones a start produces.
        wired_video, wired_audio, wifi_video, wifi_audio = start_both(ctx, run)
        trackers = wired_trackers(run.receivers)
        collect(SETTLE_SECONDS + VIDEO_SECONDS)
        wired_vs, wired_as = wired_video.snapshot(), wired_audio.snapshot()
        wifi_vs, wifi_as = wifi_video.snapshot(), wifi_audio.snapshot()
        audio_health(ctx, wifi_as, ws.audio_rate(ctx.standard, True) / sr.WIFI_AUDIO_SAMPLES, "Wi-Fi audio")
        audio_health(ctx, wired_as, 250.0, "wired audio")
        video_health(ctx, wifi_vs, "Wi-Fi video", BARS_FPS)
        video_health(ctx, wired_vs, "wired video", 0.8 * ws.VIC_HZ[ctx.standard])
        for name, tracker in trackers.items():
            tracker_clean(name, tracker, ctx.max_loss)
        wifi_pic = static_picture(ctx, wifi_video, "Wi-Fi")
        wired_pic = static_picture(ctx, wired_video, "wired")
        expect(wifi_pic == wired_pic, "the Wi-Fi picture and the wired picture differ")
        wired_hosts = sr.sender_addresses(wired_vs.senders | wired_as.senders)
        wifi_hosts = sr.sender_addresses(wifi_vs.senders | wifi_as.senders)
        expect(len(wired_hosts) == 1 and len(wifi_hosts) == 1 and wired_hosts != wifi_hosts,
               f"the wired streams came from {sorted(wired_hosts)}, the Wi-Fi streams from "
               f"{sorted(wifi_hosts)}: two interfaces are two addresses")
        expect(wired_vs.sequence.missing <= ctx.max_loss * wired_vs.datagrams, "wired video loss")
    with check(f"{ctx.standard}: stopping a stream stops it on both interfaces"):
        with ws.Run(ctx.api, ctx.address) as run:
            wired_video, _, wifi_video, _ = start_both(ctx, run)
            collect(SETTLE_SECONDS)
            ws.stop_stream(ctx.api, "video")
            ws.stop_stream(ctx.api, "audio")
            collect(0.5)
            before = wired_video.snapshot().datagrams, wifi_video.snapshot().datagrams
            collect(1.0)
            after = wired_video.snapshot().datagrams, wifi_video.snapshot().datagrams
            expect(after == before, f"video kept arriving after the stop: wired +{after[0] - before[0]}, "
                                    f"Wi-Fi +{after[1] - before[1]}")


# --------------------------------------------------------------- compatibility --


def wired_fingerprint(ctx: Context, video: sr.VideoReceiver, audio: sr.AudioReceiver) -> dict:
    v, a = video.snapshot(), audio.snapshot()
    return {
        "video sizes": sorted(v.packet_sizes),
        "video encodings": sorted(v.encodings),
        "video heights": sorted(v.heights),
        "video source ports": sorted(sr.sender_ports(v.senders)),
        "audio sizes": sorted(a.packet_sizes),
        "audio source ports": sorted(sr.sender_ports(a.senders)),
    }


def wired_only(ctx: Context, label: str, options: dict | None = None,
               with_wifi: bool = False) -> dict:
    """Master's calls: wired video and audio, started with `ip` only (plus `options`)."""
    options = options or {}
    with ws.Run(ctx.api, ctx.address) as run:
        wired_video = run.video(wifi=False, **options)
        wired_audio = run.audio(wifi=False)
        trackers = wired_trackers(run.receivers)
        if with_wifi:
            run.video(wifi=True)
            run.audio(wifi=True)
        collect(SETTLE_SECONDS + VIDEO_SECONDS)
        for name, tracker in trackers.items():
            tracker_clean(f"{label} {name}", tracker, ctx.max_loss)
        stats = wired_video.snapshot()
        expect(stats.malformed == 0 and set(stats.encodings) == {sr.ENCODING_RAW},
               f"{label}: wired video encodings {dict(stats.encodings)}, malformed {stats.malformed}")
        expect(set(stats.packet_sizes) == {780} and set(stats.heights) == {ctx.lines},
               f"{label}: wired video packets {dict(stats.packet_sizes)}, heights {dict(stats.heights)}")
        expect(wired_audio.snapshot().packet_sizes.keys() == {770},
               f"{label}: wired audio packets {dict(wired_audio.snapshot().packet_sizes)}")
        fingerprint = wired_fingerprint(ctx, wired_video, wired_audio)
        fingerprint["fps"] = stats.fps
        return fingerprint


def case_wired(ctx: Context, wifi_skip: str) -> None:
    """`wifi_skip` is why Wi-Fi streams cannot run on this device, or empty when they can."""
    ws.load_fixture(ctx.api, ws.MODE_BARS)
    with check(f"{ctx.standard}: wired streams, master's calls only"):
        alone = wired_only(ctx, "alone")
        detail(f"{ {k: v for k, v in alone.items() if k != 'fps'} }, {alone['fps']:.1f} fps")
        expect(alone["video source ports"] == [ws.VIDEO_SOURCE_PORT]
               and alone["audio source ports"] == [ws.AUDIO_SOURCE_PORT],
               f"source ports {alone['video source ports']}, {alone['audio source ports']}")
        expect(alone["fps"] >= 0.8 * ws.VIC_HZ[ctx.standard], f"wired video at {alone['fps']:.1f} fps")
    with check(f"{ctx.standard}: wired streams with interface=ethernet are the same"):
        explicit = wired_only(ctx, "interface=ethernet", {"interface": "ethernet"})
        expect({k: v for k, v in explicit.items() if k != "fps"}
               == {k: v for k, v in alone.items() if k != "fps"},
               f"interface=ethernet changed the wired streams: {explicit} against {alone}")
    if wifi_skip:
        check_start(f"{ctx.standard}: wired streams while Wi-Fi streams run")
        check_skip(wifi_skip)
    else:
        with check(f"{ctx.standard}: wired streams while Wi-Fi streams run"):
            together = wired_only(ctx, "with Wi-Fi", with_wifi=True)
            expect({k: v for k, v in together.items() if k != "fps"}
                   == {k: v for k, v in alone.items() if k != "fps"},
                   f"the wired streams changed while Wi-Fi ran: {together} against {alone}")
            expect(together["fps"] >= 0.9 * alone["fps"],
                   f"wired video fell from {alone['fps']:.1f} to {together['fps']:.1f} fps")
    with check(f"{ctx.standard}: wired palette packets"):
        with ws.Run(ctx.api, ctx.address) as run:
            video = run.video(wifi=False, palette=1)
            collect(2.5)
            stats = video.snapshot()
            expect(stats.palette_packets >= 1 and stats.malformed == 0 and set(stats.heights) == {ctx.lines},
                   f"palette=1: {stats.palette_packets} palette packets, {stats.malformed} malformed")
            expect(set(stats.packet_sizes) == {780, 60}, f"palette=1 packet sizes {dict(stats.packet_sizes)}")
    with check(f"{ctx.standard}: debug stream, on the wire, while Wi-Fi audio runs"):
        with ws.Run(ctx.api, ctx.address) as run:
            if not wifi_skip:
                run.audio(wifi=True)
            sock_sink = sr.VideoReceiver()
            tracker = StreamPacketTracker(StreamKind.DEBUG, logger=lambda *_: None)
            sock_sink.tap = tracker.note_packet
            udp = sr.UdpReceiver(sock_sink, group=run.group, name="debug").start()
            try:
                code, text = ws.start_stream(ctx.api, "debug", f"{run.group}:{udp.port}")
                expect(code == 200, f"debug:start answered HTTP {code}: {text[:120]}")
                collect(1.5)
            finally:
                teardown_step("stop debug", lambda: ws.stop_stream(ctx.api, "debug"))
                udp.stop()
            snap = tracker.snapshot()
            expect(snap.packets_received > 0 and not (snap.size_errors or snap.header_errors
                                                      or snap.structure_errors),
                   f"debug stream: {snap}")


# ------------------------------------------------------------------ options --


def refused(ctx: Context, stream: str, address: str, **params: object) -> None:
    """The start has to answer a 4xx; a start that works is stopped again."""
    code, text = ws.start_stream(ctx.api, stream, address, **params)
    try:
        detail(f"{stream}:start {params} -> HTTP {code} {' '.join(text.split())[:80]}")
        expect(400 <= code < 500, f"{stream}:start {params} answered HTTP {code}, expected a 4xx")
    finally:
        teardown_step(f"stop {stream}", lambda: ws.stop_stream(ctx.api, stream))


def arrivals(receivers: dict[str, object], seconds: float) -> dict[str, int]:
    """Datagrams each receiver got during the next `seconds`."""
    before = {name: sink.snapshot().datagrams for name, sink in receivers.items()}
    collect(seconds)
    return {name: sink.snapshot().datagrams - before[name] for name, sink in receivers.items()}


def case_selective_stop(ctx: Context) -> None:
    """`:stop?interface=` stops one interface of a stream and leaves the other running."""
    for stream in ("video", "audio"):
        for first, second in (("wifi", "ethernet"), ("ethernet", "wifi")):
            with check(f"stopping {stream} on {first} leaves {stream} on {second} running"), \
                    ws.Run(ctx.api, ctx.address) as run:
                wired_video, wired_audio, wifi_video, wifi_audio = start_both(ctx, run)
                streams = {"video": {"wifi": wifi_video, "ethernet": wired_video},
                           "audio": {"wifi": wifi_audio, "ethernet": wired_audio}}
                this = streams[stream]
                every = {f"{kind} {where}": sink for kind, pair in streams.items()
                         for where, sink in pair.items()}
                collect(SETTLE_SECONDS)
                running = arrivals(every, 0.5)
                expect(all(running.values()), f"before the stop, packets arrived as {running}")
                code, text = ws.stop_interface(ctx.api, stream, first)
                expect(code == 200, f"{stream}:stop?interface={first} answered HTTP {code}: {text[:100]}")
                collect(0.5)
                after = arrivals(every, 1.0)
                expect(after[f"{stream} {first}"] == 0,
                       f"{stream} on {first} kept arriving after its stop: {after}")
                expect(all(count > 0 for name, count in after.items() if name != f"{stream} {first}"),
                       f"another stream stopped with {stream} on {first}: {after}")
                code, text = ws.stop_interface(ctx.api, stream, second)
                expect(code == 200, f"{stream}:stop?interface={second} answered HTTP {code}: {text[:100]}")
                collect(0.5)
                last = arrivals(this, 1.0)
                expect(not any(last.values()), f"{stream} kept arriving after both stops: {last}")
    with check("an unknown interface on stop is refused and stops nothing"), \
            ws.Run(ctx.api, ctx.address) as run:
        wired_video, wired_audio, wifi_video, wifi_audio = start_both(ctx, run)
        every = {"wired video": wired_video, "wired audio": wired_audio,
                 "Wi-Fi video": wifi_video, "Wi-Fi audio": wifi_audio}
        collect(SETTLE_SECONDS)
        for stream in ("video", "audio"):
            code, text = ws.stop_interface(ctx.api, stream, "bluetooth")
            detail(f"{stream}:stop?interface=bluetooth -> HTTP {code} {' '.join(text.split())[:80]}")
            expect(code == 400, f"{stream}:stop?interface=bluetooth answered HTTP {code}, expected 400")
        running = arrivals(every, 1.0)
        expect(all(running.values()), f"a refused stop stopped a stream: {running}")


def case_options(ctx: Context) -> None:
    case_selective_stop(ctx)
    with check("a Wi-Fi stream refuses a multicast group"):
        refused(ctx, "video", f"{ctx.api.target.video_group}:11000", interface="wifi")
    with check("an unknown interface is refused"):
        refused(ctx, "audio", f"{ctx.address}:11001", interface="bluetooth")
    with check("the debug stream has no Wi-Fi interface"):
        refused(ctx, "debug", f"{ctx.address}:11002", interface="wifi")
    with check("an option of the other stream, or of Wi-Fi on the wire, is refused"):
        video, audio = f"{ctx.address}:11000", f"{ctx.address}:11001"
        refused(ctx, "video", video, interface="wifi", encoding="mulaw")
        refused(ctx, "video", video, interface="wifi", rate=24000)
        refused(ctx, "audio", audio, interface="wifi", encoding="raw")
        refused(ctx, "audio", audio, interface="wifi", interval=2)
        refused(ctx, "video", video, encoding="packbits")
    with check("a Wi-Fi stream is retargeted by a second start and stops on request"), \
            ws.Run(ctx.api, ctx.address) as run:
        first = run.audio(name="first")
        collect(0.8)
        expect(first.snapshot().datagrams > 0, "the first Wi-Fi audio receiver got nothing")
        second = run.audio(name="second")
        collect(0.8)
        before = first.snapshot().datagrams
        collect(0.8)
        expect(first.snapshot().datagrams == before, "the first receiver still gets packets after a retarget")
        expect(second.snapshot().datagrams > 0, "the second receiver got nothing after a retarget")
        ws.stop_stream(ctx.api, "audio")
        ws.stop_stream(ctx.api, "audio")  # stopping a stopped stream is not an error
        collect(0.3)
        before = second.snapshot().datagrams
        collect(0.8)
        expect(second.snapshot().datagrams == before, "Wi-Fi audio kept arriving after the stop")
    with check("a stream restarts with the same counters after a stop"), ws.Run(ctx.api, ctx.address) as run:
        audio = run.audio()
        collect(0.8)
        ws.stop_stream(ctx.api, "audio")
        collect(0.3)
        audio2 = run.audio(name="again")
        collect(0.8)
        stats = audio2.snapshot()
        expect(stats.datagrams > 0 and stats.sequence.missing == 0 and audio.snapshot().datagrams > 0,
               f"restarted Wi-Fi audio: {stats.datagrams} packets, {stats.sequence.missing} missing")
    standards = ws.standards(ctx.api, "both")
    check_start("a change of video standard during a Wi-Fi video stream")
    if len(standards) < 2:
        check_skip("the device cannot switch between PAL and NTSC")
        return
    with check("a change of video standard during a Wi-Fi video stream"):
        ws.set_standard(ctx.api, "PAL")
        ws.load_fixture(ctx.api, ws.MODE_BARS)
        with ws.Run(ctx.api, ctx.address) as run:
            video = run.video()
            collect(SETTLE_SECONDS + 1.0)
            expect(set(video.snapshot().heights) == {sr.PAL_LINES}, "the PAL stream is not 272 lines")
            numbers: list[int] = []
            video.tap = lambda data, _now: (None if sr.is_palette_datagram(data)
                                            else numbers.append(int.from_bytes(data[:2], "little")))
            ws.set_standard(ctx.api, "NTSC")
            try:
                ws.wait_until(lambda: sr.NTSC_LINES in video.snapshot().heights, 15.0,
                              "240 line frames after the change to NTSC")
            finally:
                detail(f"heights seen {dict(video.snapshot().heights)}")
            # A restarted stream counts its packets from 0 again. The receiver keeps its last number
            # when one arrives out of order, so the restart is looked for in the arrival order.
            restart = [(before, after) for before, after in pairwise(numbers)
                       if after < RESTART_NEAR and after + RESTART_NEAR < before]
            expect(restart, f"the video packet numbers did not restart near 0: {len(numbers)} packets "
                            f"from {numbers[0] if numbers else None}, lowest {min(numbers, default=None)}")


# --------------------------------------------------------------------- main --


CASES = ("audio", "video", "av", "rate", "concurrent", "wired", "options")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--case", choices=CASES, default="audio")
    parser.add_argument("--standard", choices=("both", "PAL", "NTSC"), default="both")
    parser.add_argument("--receiver", default=None,
                        help="address of this host as the device reaches it over Wi-Fi")
    parser.add_argument("--max-loss", type=float, default=DEFAULT_MAX_LOSS,
                        help="packet loss accepted in a short run (default: %(default)s)")
    parser.add_argument("--max-audio-gap", type=float, default=DEFAULT_MAX_AUDIO_GAP_S,
                        help="longest wait between audio packets in seconds (default: %(default)s)")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    detail(f"receiver address {address}")
    wifi_skip = ""
    try:
        ws.require_wifi(api, address)
    except ws.Unsupported as exc:
        wifi_skip = str(exc)
        if args.case != "wired":
            suite_skip(SUITE, str(exc))
            return 0
        detail(f"no Wi-Fi streaming: {exc}")
    original = ws.current_standard(api)
    try:
        for standard in ws.standards(api, args.standard):
            if standard != ws.current_standard(api):
                ws.set_standard(api, standard)
            ctx = Context(api, address, args.max_loss, args.max_audio_gap, standard)
            detail(f"video standard {standard}")
            if args.case == "options":
                case_options(ctx)
                break
            if args.case == "wired":
                case_wired(ctx, wifi_skip)
            else:
                {"audio": case_audio, "video": case_video, "av": case_av, "rate": case_rate,
                 "concurrent": case_concurrent}[args.case](ctx)
    except ws.Unsupported as exc:
        suite_skip(SUITE, str(exc))
        return 0
    except (Failure, OSError) as exc:
        suite_fail(SUITE, format_exception(exc))
        return 1
    finally:
        if original is not None and original != ws.current_standard(api):
            teardown_step("restore the video standard", lambda: ws.set_standard(api, original))
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
