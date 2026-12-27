#!/usr/bin/env python3
"""E2E: video and audio over Wi-Fi, and the wired streams beside them.

One file, one `--case` per requirement of the Wi-Fi streaming work:

  audio       Wi-Fi audio only: auto, stereo and mono, each at 48 and 24 kHz, a SID tone
              ladder decoded from the packets, none of which may be missing; NTSC runs
              `auto` only
  video       Wi-Fi video only: coded, every 4th frame, a picture that flips colour every
              frame (a torn frame has two colours) and random pixels
  av          Wi-Fi audio and video together, a SID tone ladder with colour changes
  rate        pictures that compress well arrive at the frame rate of the VIC,
              with REST calls and with sound in each channel mode at each sample rate
  concurrent  Wi-Fi and Ethernet streams together, video and audio
  wired       the wired streams are as the master firmware sends them, alone and while
              Wi-Fi streams run
  options     the API: refusals, defaults, stopping one stream of two, a change of
              video standard

A limit that a pause of the radio can break (loss, waits, frame rate) is measured once more
before it fails; a wrong sample or picture fails at once. Loss is judged per check and over
all checks of a run.

Each case runs in PAL and in NTSC when the device can switch (`--standard` limits it) and
puts the System Mode setting back afterwards. A device without Wi-Fi streaming, which
answers the first `start_wifi` with 501 (no Wi-Fi stream block), 503 (Wi-Fi link down) or a
404 without an error text (no such call), makes the suite skip with the reason; it never passes. The `wired` case still runs its wired checks on such a device.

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
from wifi_stream import expect  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_skip, check_start, detail,  # noqa: E402
                    format_exception, suite_fail, suite_ok, suite_skip)
from stream_monitor import StreamKind, StreamPacketTracker  # noqa: E402

SUITE = "wifi_stream_test"

# Packet loss accepted in a short run over the Wi-Fi link.
DEFAULT_MAX_LOSS = 0.005
# Loss that includes what follows a pause of the radio, which the device cannot prevent.
MAX_LOSS_WITH_PAUSES = 0.05
# Sound blocks are 8 ms apart. A gap this long is a stall, not jitter.
DEFAULT_MAX_AUDIO_GAP_S = 0.25
# The audio rate of the other video standard is 4% off, so the tolerance is below that.
AUDIO_RATE_TOLERANCE = 0.02
# A picture whose coded frame fits the time of one VIC frame on the link arrives at the VIC rate:
# this share of the VIC frames, counted by their numbers.
VIC_SHARE = 0.995
# The frame numbers have to advance at the VIC rate: a frame that the device leaves out without counting it
# shows nowhere else. One frame in 50 is 2%.
RATE_TOLERANCE = 0.015
RATE_SECONDS = 5.0
LOSS_FLOOR = 3          # packets that one short disturbance of the radio takes; a share of a short run would be less than one
# The colour bars code to a few hundred bytes a frame, so they arrive at about the VIC rate.
BARS_SHARE = 0.9
# Random pixels are limited by the link. This suite
# requires 5 frames a second of them, less 10% for the measurement.
MIN_FPS_LINK_BOUND = 5.0 * 0.9

# A restarted stream numbers its first packets below this.
RESTART_NEAR = 64

LADDER_SECONDS = 7.5
VIDEO_SECONDS = 4.0
SETTLE_SECONDS = 1.0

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


# ------------------------------------------------------------------ checks --


# [missing without a pause of the radio, sent] of the Wi-Fi streams over all checks of the run, by stream.
RUN_LOSS: dict[str, list[int]] = {}


def audio_health(ctx: Context, stats: sr.AudioStats, per_second: float, label: str, limit=expect) -> None:
    expect(stats.datagrams > 0, f"{label}: no packet arrived")
    expect(stats.malformed == 0, f"{label}: {stats.malformed} malformed packets: {stats.errors}")
    expect(stats.unknown_format == 0, f"{label}: {stats.unknown_format} packets of an unknown format")
    # A block over Wi-Fi is one packet or two; over Ethernet every packet has a number of its own.
    limit(abs(stats.block_rate - per_second) <= AUDIO_RATE_TOLERANCE * per_second,
          f"{label}: {stats.block_rate:.1f} blocks a second, expected {per_second:.1f} "
          f"+-{AUDIO_RATE_TOLERANCE:.0%}")
    loss_within_limits(ctx, stats, label, limit)
    limit(stats.max_interarrival_s <= ctx.max_audio_gap,
          f"{label}: {stats.max_interarrival_s * 1000:.0f} ms between two packets, limit "
          f"{ctx.max_audio_gap * 1000:.0f} ms")
    detail(f"{label}: {stats.datagrams} packets, {stats.block_rate:.1f} blocks/s, "
           f"{stats.mono_packets} mono, missing "
           f"{stats.sequence.missing}, longest wait {stats.max_interarrival_s * 1000:.0f} ms, "
           f"rms {stats.rms:.0f}")


def loss_within_limits(ctx: Context, stats: sr.VideoStats | sr.AudioStats, label: str, limit=expect) -> None:
    sent = stats.sequence.received + stats.sequence.missing
    if not label.startswith("wired"):
        total = RUN_LOSS.setdefault("video" if isinstance(stats, sr.VideoStats) else "audio", [0, 0])
        total[0] += stats.unexplained_missing
        total[1] += sent
    limit(stats.unexplained_missing <= max(LOSS_FLOOR, ctx.max_loss * sent),
          f"{label}: {stats.unexplained_missing} of {sent} packets missing without a pause of the "
          f"radio, limit {ctx.max_loss:.2%} or {LOSS_FLOOR}")
    limit(stats.packet_loss <= MAX_LOSS_WITH_PAUSES,
          f"{label}: {stats.sequence.missing} of {sent} packets missing ({stats.packet_loss:.2%}), "
          f"limit {MAX_LOSS_WITH_PAUSES:.0%}")


def loss_over_the_run(max_loss: float) -> None:
    """A small steady loss stays within the floor of every single check, and not within their sum."""
    for stream, (missing, sent) in sorted(RUN_LOSS.items()):
        expect(missing <= max(LOSS_FLOOR, max_loss * sent),
               f"{stream}: {missing} of {sent} packets missing over all checks without a pause of the radio, "
               f"limit {max_loss:.2%}")
        detail(f"{stream}: {missing} of {sent} packets missing over all checks")


def video_health(ctx: Context, stats: sr.VideoStats, label: str, min_fps: float, limit=expect) -> None:
    expect(stats.frames_complete > 1, f"{label}: {stats.frames_complete} complete frames")
    expect(stats.malformed == 0, f"{label}: {stats.malformed} malformed packets: {stats.errors}")
    expect(set(stats.heights) == {ctx.lines},
           f"{label}: frame heights {dict(stats.heights)}, expected {ctx.lines} lines in {ctx.standard}")
    loss_within_limits(ctx, stats, label, limit)
    # Judged above is how many packets were lost. Each loss spoils a frame; one more is cut by the start.
    expect(stats.frames_partial <= stats.sequence.missing + 1,
           f"{label}: {stats.frames_partial} frames have lines missing, and only {stats.sequence.missing} "
           f"packets were lost")
    limit(stats.fps >= min_fps, f"{label}: {stats.fps:.1f} frames a second, expected at least "
                                f"{min_fps:.1f}")
    detail(f"{label}: {stats.frames_complete} frames, {stats.fps:.1f} fps (VIC {stats.vic_rate:.1f}/s), "
           f"{stats.datagrams} packets, {sr.rate_text(stats)}, missing {stats.sequence.missing}, partial "
           f"{stats.frames_partial}, ended early {stats.frames_ended_early}, "
           f"longest gap {stats.max_frame_gap_s * 1000:.0f} ms")


def every_vic_frame(stats: sr.VideoStats, label: str, limit=expect) -> None:
    """Partial frames lost a packet on the link, which video_health judges. The device did send them."""
    seen = stats.frames_complete + stats.frames_partial
    span = stats.last_complete_frame - stats.first_complete_frame + 1
    limit(seen >= VIC_SHARE * span - 1,
          f"{label}: {seen} of {span} VIC frames arrived ({seen / span:.1%}), expected {VIC_SHARE:.1%}")
    vic = ws.VIC_HZ["PAL" if sr.PAL_LINES in stats.heights else "NTSC"]
    limit(stats.vic_rate >= (1 - RATE_TOLERANCE) * vic,
          f"{label}: the frame numbers advance {stats.vic_rate:.2f} a second, the VIC draws {vic:.2f} frames")


def static_picture(ctx: Context, receiver: sr.VideoReceiver, label: str) -> bytes:
    """Every kept frame is the colour bars picture, and they are all the same."""
    frames = receiver.frames()
    sr.decode_frames(frames)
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


def ladder_run(ctx: Context, options: dict, with_video: bool):
    """Start the tone ladder with Wi-Fi audio (and video); the receivers, after it has played."""
    ctx.api.machine.reset(force=True)
    program = assembler.assemble(ws.LADDER_SOURCE)
    rate = ws.audio_rate(ctx.standard, options.get("sample_rate") == 24000)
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


def check_tones(ctx: Context, audio: sr.AudioReceiver, stats: sr.AudioStats, rate: float, limit) -> None:
    """The tone ladder. Where packets are lost or late, a note that is not there is the radio's."""
    try:
        detail(ws.check_ladder(audio.mono_samples, rate, ctx.standard))
    except Failure as exc:
        if not stats.sequence.missing and stats.max_interarrival_s <= ctx.max_audio_gap:
            raise
        limit(False, str(exc))


def case_audio(ctx: Context) -> None:
    for label, options in ws.sound_options():
        # The standard changes the pitch and the packet rate, not the packing; wifi-stream-equal has every mode in both.
        if ctx.standard != "PAL" and options.get("channel_mode", "auto") != "auto":
            continue
        def measure(limit, label=label, options=options) -> None:
            audio, stats, _, _ = ladder_run(ctx, options, with_video=False)
            audio_health(ctx, stats, ws.block_rate(ctx.standard), label, limit)
            limit(stats.sequence.missing == 0, f"{label}: {stats.sequence.missing} packets missing")
            fault = ws.format_faults(stats, options)
            expect(fault is None, f"{label}: {fault}")
            rate = ws.audio_rate(ctx.standard, options.get("sample_rate") == 24000)
            check_tones(ctx, audio, stats, rate, limit)

        with check(f"{ctx.standard}: audio only, {label}"):
            ws.repeat_once(measure)


# ------------------------------------------------------------------- video --


def flip_colours(frames: list[sr.Frame]) -> tuple[list[tuple[int, int]], list[str]]:
    """Colour of every frame of the flip picture, and what was wrong with any."""
    sequence, errors = [], []
    for frame in frames:
        try:
            sequence.append((frame.index, ws.flip_colour(frame.indices)))
        except Failure as exc:
            errors.append(f"frame {frame.number}: {exc}")
    return sequence, errors


def case_video(ctx: Context) -> None:
    ws.load_fixture(ctx.api, ws.MODE_BARS)
    bars_fps = BARS_SHARE * ws.VIC_HZ[ctx.standard]
    variants = (
        ("coded", {}, bars_fps, 1),
        ("every 4th frame", {"frame_interval": 4}, bars_fps / 4, 4),
    )
    for label, options, min_fps, interval in variants:
        def bars(limit, label=label, options=options, min_fps=min_fps, interval=interval) -> None:
            with ws.Run(ctx.api, ctx.address) as run:
                video = run.video(**options)
                collect(SETTLE_SECONDS + VIDEO_SECONDS)
                stats = video.snapshot()
                video_health(ctx, stats, label, min_fps, limit)
                expect(set(stats.encodings) == {sr.ENCODING_CONTEXT}, f"{label}: encodings {dict(stats.encodings)}")
                expect(stats.min_step is not None and stats.min_step >= interval,
                       f"{label}: frame numbers {stats.min_step} apart, at most one frame in {interval}")
                static_picture(ctx, video, label)

        with check(f"{ctx.standard}: video only, bars picture, {label}"):
            ws.repeat_once(bars)

    def flip(limit) -> None:
        with ws.Run(ctx.api, ctx.address) as run:
            flips = ws.FrameLog()
            video = run.video()
            video.on_frame = flips
            collect(SETTLE_SECONDS + VIDEO_SECONDS)
            stats = video.snapshot()
            video_health(ctx, stats, "flip", MIN_FPS_LINK_BOUND, limit)
            every_vic_frame(stats, "flip", limit)
            sequence, errors = flip_colours(flips.decoded())
            expect(not errors, f"torn frames: {errors[:3]}")
            steps = [(a, b) for (ia, a), (ib, b) in pairwise(sequence)
                     if ib - ia == 1]
            expect(steps and all(a != b for a, b in steps),
                   "two consecutive frames had the same colour: the stream repeats or merges frames")
            detail(f"{len(sequence)} frames, {len(steps)} consecutive pairs, all alternate")

    ws.load_fixture(ctx.api, ws.MODE_FLIP)
    with check(f"{ctx.standard}: video only, one colour per frame"):
        ws.repeat_once(flip)

    def noise(limit) -> None:
        with ws.Run(ctx.api, ctx.address) as run:
            video = run.video()
            collect(SETTLE_SECONDS + VIDEO_SECONDS)
            stats = video.snapshot()
            video_health(ctx, stats, "noise", MIN_FPS_LINK_BOUND, limit)
            frames = video.frames()
            expect(len({f.packed for f in frames}) == 1, "a static noise picture changed between frames")
            detail(f"{stats.octets / stats.frames_complete:.0f} bytes a frame on the wire")

    ws.load_fixture(ctx.api, ws.MODE_NOISE)
    with check(f"{ctx.standard}: video only, random pixels"):
        ws.repeat_once(noise)


# ---------------------------------------------------------------- audio+video --


def case_av(ctx: Context) -> None:
    def measure(limit) -> None:
        audio, astats, vstats, colours = ladder_run(ctx, {}, with_video=True)
        audio_health(ctx, astats, ws.block_rate(ctx.standard), "audio", limit)
        video_health(ctx, vstats, "video", MIN_FPS_LINK_BOUND, limit)
        every_vic_frame(vstats, "video", limit)
        check_tones(ctx, audio, astats, ws.audio_rate(ctx.standard, False), limit)
        found = len(colours.colours)
        expect(found >= 8, f"the tone ladder showed {found} background colours, expected 8 or more")
        detail(f"{found} background colours in {vstats.frames_complete} frames")

    with check(f"{ctx.standard}: audio and video together, tone ladder"):
        ws.repeat_once(measure)


def case_rate(ctx: Context) -> None:
    pictures = (
        ("one colour per frame", lambda: ws.load_fixture(ctx.api, ws.MODE_FLIP)),
        ("BASIC start screen", lambda: ws.show_basic_screen(ctx.api)),
        ("two rows of text at the bottom", lambda: ws.show_text_at_bottom(ctx.api, 2)),
    )
    for label, show in pictures:
        show()
        for sound, options in ws.sound_options():
            # Stereo at 48 kHz leaves video the least of the link; the other modes run with the smallest picture.
            if show is not pictures[0][1] and options != {"channel_mode": "stereo", "sample_rate": 48000}:
                continue
            def measure(limit, options=options) -> None:
                with ws.Run(ctx.api, ctx.address) as run:
                    wired = run.video(wifi=False)
                    run.audio(**options)
                    wifi = run.video()
                    end = time.monotonic() + RATE_SECONDS
                    while time.monotonic() < end:
                        ctx.api.version()  # REST traffic beside the streams
                        time.sleep(0.25)
                    stats, reference = wifi.snapshot(), wired.snapshot()
                    video_health(ctx, stats, "Wi-Fi", MIN_FPS_LINK_BOUND, limit)
                    every_vic_frame(stats, "Wi-Fi", limit)
                    every_vic_frame(reference, "wired", limit)
                    detail(f"Wi-Fi {stats.fps:.2f}, wired {reference.fps:.2f} frames a second, "
                           f"{stats.octets / stats.frames_complete:.0f} bytes a frame")

            with check(f"{ctx.standard}: {label}, audio {sound}: the frame rate of the VIC"):
                ws.repeat_once(measure)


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
    def measure(limit) -> None:
        with ws.Run(ctx.api, ctx.address) as run:
            # Receivers exist before their streams, so the trackers are attached after the start
            # but before any packet is judged: their first packets are the ones a start produces.
            wired_video, wired_audio, wifi_video, wifi_audio = start_both(ctx, run)
            trackers = wired_trackers(run.receivers)
            collect(SETTLE_SECONDS + VIDEO_SECONDS)
            wired_vs, wired_as = wired_video.snapshot(), wired_audio.snapshot()
            wifi_vs, wifi_as = wifi_video.snapshot(), wifi_audio.snapshot()
            audio_health(ctx, wifi_as, ws.block_rate(ctx.standard), "Wi-Fi audio", limit)
            audio_health(ctx, wired_as, 250.0, "wired audio", limit)
            video_health(ctx, wifi_vs, "Wi-Fi video", BARS_SHARE * ws.VIC_HZ[ctx.standard], limit)
            video_health(ctx, wired_vs, "wired video", 0.8 * ws.VIC_HZ[ctx.standard], limit)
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

    with check(f"{ctx.standard}: Wi-Fi and Ethernet streams together"):
        ws.repeat_once(measure)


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


def wired_only(ctx: Context, label: str, with_wifi: bool = False) -> dict:
    """Wired video and audio, started with `ip` only."""
    with ws.Run(ctx.api, ctx.address) as run:
        wired_video = run.video(wifi=False)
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
                code, text = ws.call_stream(ctx.api, "debug", "start", ip=f"{run.group}:{udp.port}")
                expect(code == 200, f"debug:start answered HTTP {code}: {text[:120]}")
                collect(1.5)
            finally:
                ws.restore_step("stop debug", lambda: ws.stop_stream(ctx.api, "debug", wifi=False))
                udp.stop()
            snap = tracker.snapshot()
            expect(snap.packets_received > 0 and not (snap.size_errors or snap.header_errors
                                                      or snap.structure_errors),
                   f"debug stream: {snap}")


# ------------------------------------------------------------------ options --


def refused(ctx: Context, stream: str, command: str, address: str, message: str = "",
            **params: object) -> None:
    """The start has to answer 400 with `message`; a start that works is stopped again."""
    code, text = ws.call_stream(ctx.api, stream, command, ip=address, **params)
    detail(f"{stream}:{command} {params} -> HTTP {code} {' '.join(text.split())[:80]}")
    if code == 200:
        ws.restore_step(f"stop {stream}", lambda: ws.stop_stream(ctx.api, stream, command == "start_wifi"))
    expect(code == 400, f"{stream}:{command} {params} answered HTTP {code}, expected 400")
    expect(message in text, f"{stream}:{command} {params}: {' '.join(text.split())[:120]!r} "
                            f"does not say {message!r}")


def arrivals(receivers: dict[str, object], seconds: float) -> dict[str, int]:
    """Datagrams each receiver got during the next `seconds`."""
    before = {name: sink.snapshot().datagrams for name, sink in receivers.items()}
    collect(seconds)
    return {name: sink.snapshot().datagrams - before[name] for name, sink in receivers.items()}


def case_selective_stop(ctx: Context) -> None:
    """`stop` and `stop_wifi` each stop their own stream and leave the other running."""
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
                ws.stop_stream(ctx.api, stream, first == "wifi")
                collect(0.5)
                after = arrivals(every, 1.0)
                expect(after[f"{stream} {first}"] == 0,
                       f"{stream} on {first} kept arriving after its stop: {after}")
                expect(all(count > 0 for name, count in after.items() if name != f"{stream} {first}"),
                       f"another stream stopped with {stream} on {first}: {after}")
                ws.stop_stream(ctx.api, stream, second == "wifi")
                collect(0.5)
                last = arrivals(this, 1.0)
                expect(not any(last.values()), f"{stream} kept arriving after both stops: {last}")


def case_options(ctx: Context) -> None:
    case_selective_stop(ctx)
    with check("a Wi-Fi stream refuses a multicast group"):
        refused(ctx, "video", "start_wifi", f"{ctx.api.target.video_group}:11000")
    with check("the debug stream has no Wi-Fi calls"):
        refused(ctx, "debug", "start_wifi", f"{ctx.address}:11002")
        code, text = ws.call_stream(ctx.api, "debug", "stop_wifi")
        expect(code == 400, f"debug:stop_wifi answered HTTP {code}, expected 400: {text[:100]}")
    with check("an option of the other stream, or of Wi-Fi on the wire, is refused"):
        video, audio = f"{ctx.address}:11000", f"{ctx.address}:11001"
        refused(ctx, "video", "start_wifi", video, "Channel_mode is only valid for the audio stream",
                channel_mode="mono")
        refused(ctx, "video", "start_wifi", video, "Sample_rate is only valid for the audio stream",
                sample_rate=24000)
        refused(ctx, "audio", "start_wifi", audio, frame_interval=2)
        refused(ctx, "audio", "start", audio, channel_mode="mono")
    with check("a value that a sound option does not have, and an empty destination, are refused"):
        for value in ("left", ""):
            refused(ctx, "audio", "start_wifi", f"{ctx.address}:11001",
                    "Channel_mode must be auto, stereo or mono", channel_mode=value)
        refused(ctx, "audio", "start_wifi", f"{ctx.address}:11001", "Sample_rate must be 24000 or 48000",
                sample_rate=44100)
        for stream in ("video", "audio"):
            refused(ctx, stream, "start_wifi", "", "Invalid Parameter")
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
    with check("Wi-Fi audio restarts with a fresh block counter after a stop"), ws.Run(ctx.api, ctx.address) as run:
        audio = run.audio()
        collect(0.8)
        ws.stop_stream(ctx.api, "audio")
        collect(0.3)
        audio2 = run.audio(name="again")
        collect(0.8)
        stats = audio2.snapshot()
        expect(stats.sequence.first is not None and stats.sequence.first < RESTART_NEAR
               and stats.sequence.missing == 0 and audio.snapshot().datagrams > 0,
               f"restarted Wi-Fi audio: first block {stats.sequence.first}, {stats.datagrams} packets, "
               f"{stats.sequence.missing} missing")
    standards = ws.standards(ctx.api, "both")
    if len(standards) < 2:
        check_start("a change of video standard during a Wi-Fi video stream")
        check_skip("the device cannot switch between PAL and NTSC")
        return
    with check("a change of video standard during a Wi-Fi video stream"):
        ws.set_standard(ctx.api, "PAL")
        ws.load_fixture(ctx.api, ws.MODE_BARS)
        sound = {"channel_mode": "mono", "sample_rate": 24000}
        with ws.Run(ctx.api, ctx.address) as run:
            audio = run.audio(**sound)
            video = run.video()
            collect(SETTLE_SECONDS + 1.0)
            expect(set(video.snapshot().heights) == {sr.PAL_LINES}, "the PAL stream is not 272 lines")
            numbers: list[int] = []
            video.tap = lambda data, _now: (None if sr.is_palette_datagram(data)
                                            else numbers.append(int.from_bytes(data[:2], "little")))
            # A restarted stream counts its packets from 0 again. The receiver keeps its last number
            # when one arrives out of order, so the restart is looked for in the arrival order.
            # The video format changes before the stream restarts, so a 240 line frame can come first.
            def restarted() -> bool:
                return any(after < RESTART_NEAR and after + RESTART_NEAR < before
                           for before, after in pairwise(numbers))

            ws.set_standard(ctx.api, "NTSC")
            try:
                ws.wait_until(lambda: restarted() and sr.NTSC_LINES in video.snapshot().heights, 15.0,
                              "a restart of the packet numbers near 0, with 240 line frames")
            finally:
                detail(f"heights seen {dict(video.snapshot().heights)}, {len(numbers)} packets "
                       f"from {numbers[0] if numbers else None}, lowest {min(numbers, default=None)}")
            collect(SETTLE_SECONDS)
            audio.begin_measurement()
            collect(1.0)
            stats = audio.snapshot()
            fault = ws.format_faults(stats, sound)
            expect(stats.datagrams > 0 and fault is None,
                   f"after the change {stats.datagrams} sound packets, {fault}")
            listed = [entry for entry in ctx.api.streams.running()
                      if entry["stream"] == "audio" and entry["interface"] == "wifi"]
            expect([{name: entry.get(name) for name in sound} for entry in listed] == [sound],
                   f"after the change the device lists {listed}")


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
    RUN_LOSS.clear()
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
    failure = skipped = ""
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
        if RUN_LOSS:
            with check("packet loss over all checks of the run"):
                loss_over_the_run(args.max_loss)
    except ws.Unsupported as exc:
        skipped = str(exc)
    except (Failure, OSError) as exc:
        failure = format_exception(exc)
    finally:
        if original is not None and original != ws.current_standard(api):
            ws.restore_step("restore the video standard", lambda: ws.set_standard(api, original))
    return ws.close_suite(SUITE, (suite_ok, suite_fail, suite_skip), failure, skipped)


if __name__ == "__main__":
    raise SystemExit(main())
