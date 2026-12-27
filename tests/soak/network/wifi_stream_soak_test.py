#!/usr/bin/env python3
# SOAK: Wi-Fi and wired streams together, with screenshots, palette changes, start and stop cycles and PAL/NTSC switches.

"""Run every use of the Wi-Fi streams together and look for what accumulates.

Every iteration is one video standard and has two parts:

  steady   Wi-Fi audio and video of the colour bars picture, with the wired audio and video
           streams, a file transfer and a REST probe beside them, in windows of 10 s. Every
           30 s four clients take a screenshot at the same time (raw and PNG), and each has to
           equal the frame of the stream. Every 30 s the palette changes through the command
           interface, and both video streams have to announce it.
  cycles   `--cycles` starts and stops of both Wi-Fi streams. Each start has to deliver
           packets numbered from 0 within 5 s, and each stop has to end the packets within
           half a second. The packets lost in all cycles together stay within `--max-loss`.
           The place of every loss is recorded. Losses among the first or last packets of a
           stream in three cycles or more fail the run, however few they are.

The sound has the default settings. Before the first iteration, a steady part runs once each with
48 kHz stereo, 24 kHz stereo and 24 kHz mono.

The standard alternates between PAL and NTSC from one iteration to the next on a device that
can switch; the switch resets the machine, so every iteration starts the streams afresh.
At the end a screenshot and a start of both Wi-Fi streams have to succeed at the first attempt:
the firmware refuses them while the gateware still holds a buffer.

Free heap (`GET /v1/machine:heap`) is read after every iteration. The first iteration is the
warm-up; the free heap after any later one must not be more than `--heap-tolerance` bytes below
it. A firmware without the call reports the heap as not measured, and the check is left out.

Not covered: a Wi-Fi link that drops and returns during a stream (the firmware stops both
Wi-Fi streams on that event). The run could cause it through a change of the Wi-Fi settings
over REST, but that setting bounces the link the control connection may be using, and its
names have not been verified on a device, so the step is not in the run.

`--profile stress` runs for ten minutes and `--profile soak` for half an hour; `--hours` sets
another length. The summary of every iteration and the totals are written as JSON to
`--summary` (default: a file in the temporary directory, named in the output).

    tests/soak/network/wifi_stream_soak_test.py -H u64 --profile stress
"""

import argparse
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import stream_receiver as sr  # noqa: E402
import uci as uci_lib  # noqa: E402
import wifi_load as wl  # noqa: E402
import wifi_stream as ws  # noqa: E402
from wifi_stream import expect  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, detail, format_exception, progress,  # noqa: E402
                    progress_done, suite_fail, suite_ok, suite_skip)

SUITE = "wifi_stream_soak_test"

PROFILE_SECONDS = {"stress": 10 * 60, "soak": 30 * 60}
STEADY_MINUTES = {"stress": 2.0, "soak": 5.0}
SCREENSHOT_EVERY_S = 30.0
SCREENSHOT_CLIENTS = 4
PALETTES = tuple(tuple(((k + 17 * i) & 255, (255 - 13 * i) & 255, (29 * i + k) & 255) for i in range(16))
                 for k in (40, 90))
START_SECONDS = 5.0
HOLD_SECONDS = 2.0
STOP_DRAIN_SECONDS = 0.5
SILENCE_SECONDS = 1.0
EDGE_PACKETS = 4
# At the loss of the link, about one packet in 3000, 60 cycles have fewer than one loss at an edge.
MAX_EDGE_CYCLES = 2


def screenshots(api: UltimateApi, video, lines: int) -> list[str]:
    """One screenshot by every client at the same time; what was wrong with any."""
    frame = video.frames()[-1]
    streamed = frame.indices  # decoded once, not by every client
    def one(index: int) -> str | None:
        raw = index % 2 == 0
        try:
            client = UltimateApi(api.host, api.rest.password, api.rest.timeout)
            indices = ws.decode_screenshot(ws.fetch_screenshot(client, raw), raw, lines)
            expect(indices == streamed, "the screenshot differs from the streamed frame")
        except (Failure, OSError, ws.Unsupported) as exc:
            return format_exception(exc)
        return None
    with ThreadPoolExecutor(SCREENSHOT_CLIENTS) as pool:
        return [error for error in pool.map(one, range(SCREENSHOT_CLIENTS)) if error]


def steady(api: UltimateApi, args, address: str, standard: str, seconds: float,
           deadline: float | None = None, sound: dict | None = None) -> dict:
    lines = ws.lines_of(standard)
    ws.load_fixture(api, ws.MODE_BARS)
    ftp = wl.FtpLoad(api.host, args.password or None, args.timeout)
    rest = wl.RestProbe(api)
    uci = uci_lib.Uci(api.machine)
    shots = {"taken": 0, "failed": []}
    palettes = {"changed": 0, "failed": []}
    result: dict = {"phase": "steady", "standard": standard, "seconds": seconds}
    with ws.Run(api, address) as run:
        wired_audio = run.audio(wifi=False)
        wired_video = run.video(wifi=False, palette=1)
        audio = run.audio(**(sound or {}))
        video = run.video(palette=1)
        time.sleep(1.5)
        timeline = wl.Timeline(video, audio)
        ftp.start()
        rest.start()
        started = time.monotonic()
        if deadline is not None:
            seconds = max(10.0, deadline - started)
            result["seconds"] = seconds
        every = min(SCREENSHOT_EVERY_S, seconds / 3)  # a short run still takes some
        next_shot = started + every
        next_palette = started + every / 2
        while time.monotonic() - started < seconds:
            time.sleep(1.0)
            window = timeline.tick()
            if window is not None:
                progress(f"{standard} {time.monotonic() - started:.0f}/{seconds:.0f}s fps {window.fps:.1f} "
                         f"audio missing {window.audio_missing}")
            if time.monotonic() - started >= seconds:
                break
            if time.monotonic() >= next_shot:
                next_shot += every
                shots["failed"] += screenshots(api, video, lines)
                shots["taken"] += SCREENSHOT_CLIENTS
            if time.monotonic() >= next_palette:
                next_palette += every
                wanted = PALETTES[palettes["changed"] % len(PALETTES)]
                try:
                    latest = video.latest_palette
                    ws.uci_palette(uci, ws.CTRL_SET_PALETTE, ws.flat(wanted))
                    ws.await_palette("the new palette", {"wired": wired_video, "Wi-Fi": video},
                                     latest.generation if latest else -1, wanted)
                except (Failure, OSError) as exc:
                    palettes["failed"].append(format_exception(exc))
                palettes["changed"] += 1
        progress_done()
        result["ftp"] = ftp.finish()
        result["rest"] = rest.finish()
        stats = audio.snapshot()
        result["audio"] = wl.audio_summary(stats)
        result["sound"] = sound or {}
        result["format_fault"] = ws.format_faults(stats, sound or {})
        result["video"] = wl.video_summary(video.snapshot())
        result["wired_audio"] = wl.audio_summary(wired_audio.snapshot())
        result["wired_video"] = wl.video_summary(wired_video.snapshot())
        result["timeline"] = timeline.worst()
        result["screenshots"] = shots
        result["palettes"] = palettes
    return result


def note_losses(result: dict, cycle: int, audio, video) -> None:
    """Record where in the two stopped streams packets are missing. The last audio packet has no successor
    that would show its loss; a lost last video packet leaves its frame open."""
    stats = video.snapshot().sequence
    for name, sequence in (("audio", audio), ("video", stats)):
        result["missing"] += sequence.missing
        result["packets"] += sequence.received
        for first, length in sequence.gaps:
            edge = first < EDGE_PACKETS or first + length > sequence.last - EDGE_PACKETS
            result["losses"].append({"cycle": cycle, "stream": name, "first": first, "length": length,
                                     "last_packet": sequence.last, "edge": edge})
    if video.ends_open():
        result["missing"] += 1
        result["losses"].append({"cycle": cycle, "stream": "video", "first": stats.last + 1, "length": 1,
                                 "last_packet": stats.last + 1, "edge": True})


def cycles(api: UltimateApi, args, address: str, standard: str) -> dict:
    result: dict = {"phase": "cycles", "standard": standard, "count": args.cycles, "failed": [],
                    "packets": 0, "missing": 0, "losses": [], "rates": []}
    for index in range(args.cycles):
        try:
            with ws.Run(api, address) as run:
                audio = run.audio()
                video = run.video()
                ws.wait_until(lambda: audio.snapshot().datagrams > 0 and video.snapshot().frames_complete > 0,
                              START_SECONDS, "packets of both streams after the start")
                time.sleep(HOLD_SECONDS)
                a, v = audio.snapshot(), video.snapshot()
                expect(a.sequence.first == 0 and v.sequence.first == 0,
                       f"the packet numbers start at {a.sequence.first} and {v.sequence.first}, not at 0")
                expect(not a.malformed and not v.malformed, f"malformed {a.malformed + v.malformed}")
                ws.stop_stream(api, "audio")
                ws.stop_stream(api, "video")
                time.sleep(STOP_DRAIN_SECONDS)
                before = audio.snapshot().datagrams, video.snapshot().datagrams
                time.sleep(SILENCE_SECONDS)
                after = audio.snapshot().datagrams, video.snapshot().datagrams
                expect(after == before, f"packets kept arriving after the stop: {before} then {after}")
                note_losses(result, index, audio.snapshot().sequence, video)
                result["rates"].append([sr.rate_text(a), sr.rate_text(v)])
        except (Failure, OSError) as exc:
            result["failed"].append(f"cycle {index}: {format_exception(exc)}")
    return result


def released(api: UltimateApi, address: str) -> list[str]:
    """What the device still refuses after everything has stopped; empty when nothing."""
    try:
        ws.fetch_screenshot(api, True)
        with ws.Run(api, address) as run:
            audio, video = run.audio(), run.video()
            ws.wait_until(lambda: audio.snapshot().datagrams > 0 and video.snapshot().frames_complete > 0,
                          START_SECONDS, "packets of both streams after the run")
    except (Failure, OSError, ws.Unsupported) as exc:
        return [format_exception(exc)]
    return []


def judge(summary: dict, args) -> None:
    failed: list[str] = []

    def criterion(label: str, body) -> None:
        try:
            with check(label):
                body()
        except Failure as exc:
            failed.append(f"{label}: {exc}")

    steadies = [p for p in summary["phases"] if p["phase"] == "steady"]
    cycle_runs = [p for p in summary["phases"] if p["phase"] == "cycles"]

    for p in steadies:
        for name in ("audio", "video", "wired_audio", "wired_video"):
            stats = p[name]
            detail(f"{p['standard']} {name}: {stats['packets_missing']} of {stats['packets'] + stats['packets_missing']} "
                   f"packets lost in {stats['gap_events']} gaps, {stats['rate']}")

    def audio_ok() -> None:
        missing = sum(p["audio"]["packets_missing"] for p in steadies)
        total = sum(p["audio"]["packets"] + p["audio"]["packets_missing"] for p in steadies)
        wait = max(p["audio"]["longest_wait_s"] for p in steadies)
        expect(missing <= args.max_loss * total and wait <= wl.MAX_STALL_S,
               f"{missing} of {total} audio packets missing, longest wait {wait * 1000:.0f} ms")
        expect(not sum(p["audio"]["malformed"] for p in steadies), "malformed audio packets")
        faults = [p["format_fault"] for p in steadies if p["format_fault"]]
        expect(not faults, f"{faults}")

    def video_ok() -> None:
        for p in steadies:
            stats = p["video"]
            expect(stats["packet_loss"] <= args.max_loss and not stats["malformed"],
                   f"{p['standard']}: video loss {stats['packet_loss']:.2%}, malformed {stats['malformed']}")
            expect(stats["frames_ended_early"] == 0,
                   f"{p['standard']}: {stats['frames_ended_early']} frames ended early")
            expect(stats["frames_partial"] <= max(1, 0.02 * stats["frames_complete"]),
                   f"{p['standard']}: {stats['frames_partial']} frames lost packets or lines")
            nominal = ws.VIC_HZ[p["standard"]]
            expect(p["timeline"]["min_fps"] >= 0.25 * nominal,
                   f"{p['standard']}: a 10 s window had {p['timeline']['min_fps']:.1f} fps")
            expect(set(stats["heights"]) == {ws.lines_of(p["standard"])},
                   f"{p['standard']}: frame heights {stats['heights']}")

    def wired_ok() -> None:
        for p in steadies:
            for name in ("wired_video", "wired_audio"):
                stats = p[name]
                expect(stats["packet_loss"] <= args.max_loss and not stats["malformed"],
                       f"{p['standard']}: {name} loss {stats['packet_loss']:.2%}, malformed {stats['malformed']}")

    def palettes_ok() -> None:
        bad = [e for p in steadies for e in p["palettes"]["failed"]]
        count = sum(p["palettes"]["changed"] for p in steadies)
        expect(count > 0 and not bad, f"{len(bad)} of {count} palette changes failed: {bad[:2]}")

    def released_ok() -> None:
        expect(not summary["refused_at_end"], f"{summary['refused_at_end']}")

    def loads_ok() -> None:
        for p in steadies:
            expect(not p["ftp"]["errors"] and not p["rest"]["errors"],
                   f"{p['standard']}: file transfer {p['ftp']['errors']}, REST {p['rest']['errors']}")

    def screenshots_ok() -> None:
        taken = sum(p["screenshots"]["taken"] for p in steadies)
        bad = [e for p in steadies for e in p["screenshots"]["failed"]]
        expect(taken > 0 and not bad, f"{len(bad)} of {taken} screenshots failed: {bad[:2]}")

    def cycles_ok() -> None:
        bad = [e for p in cycle_runs for e in p["failed"]]
        count = sum(p["count"] for p in cycle_runs)
        expect(not bad, f"{len(bad)} of {count} start and stop cycles failed: {bad[:2]}")
        missing, packets = (sum(p[name] for p in cycle_runs) for name in ("missing", "packets"))
        detail(f"{missing} of {packets + missing} packets lost in {count} cycles")
        for p in cycle_runs:
            if p["rates"]:
                detail(f"{p['standard']}, first cycle: audio {p['rates'][0][0]}; video {p['rates'][0][1]}")
        losses = [loss for p in cycle_runs for loss in p["losses"]]
        for loss in losses:
            detail(f"cycle {loss['cycle']} {loss['stream']}: {loss['length']} lost from packet {loss['first']} on, "
                   f"of {loss['last_packet'] + 1}{', at an edge' if loss['edge'] else ''}")
        expect(missing <= args.max_loss * (packets + missing), "more packets lost than --max-loss allows")
        edges = sum(len({loss["cycle"] for loss in p["losses"] if loss["edge"]}) for p in cycle_runs)
        expect(edges <= MAX_EDGE_CYCLES, f"{edges} of {count} cycles lost packets among the first or last "
                                         f"{EDGE_PACKETS} of a stream")

    def heap_ok() -> None:
        heap = [h["free"] for h in summary["heap"] if h["free"] is not None]
        if len(heap) < 3:
            detail(f"{len(heap)} heap readings: not enough to tell a trend from the warm-up")
            return
        warm = heap[0]
        detail(f"free heap after each iteration: {heap}")
        expect(min(heap[1:]) >= warm - args.heap_tolerance,
               f"free heap fell from {warm} to {min(heap[1:])} bytes, more than {args.heap_tolerance}")

    criterion("audio over the whole run", audio_ok)
    criterion("video over the whole run", video_ok)
    criterion("the wired streams beside it", wired_ok)
    criterion("palette changes reach both video streams", palettes_ok)
    criterion("after the run a screenshot and a stream start succeed at once", released_ok)
    criterion("file transfer and REST probe without error", loads_ok)
    criterion("screenshots equal the streamed frame", screenshots_ok)
    criterion(f"{args.cycles} start and stop cycles per iteration", cycles_ok)
    criterion("free heap does not fall after the warm-up", heap_ok)
    summary["criteria_failed"] = failed
    if failed:
        raise Failure("; ".join(failed))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--profile", choices=tuple(PROFILE_SECONDS), default="stress")
    parser.add_argument("--hours", type=float, default=None, help="run time, instead of the profile's")
    parser.add_argument("--steady-minutes", type=float, default=None)
    parser.add_argument("--cycles", type=int, default=15, help="start and stop cycles per iteration")
    parser.add_argument("--receiver", default=None, help="address of this host as the device reaches it over Wi-Fi")
    parser.add_argument("--max-loss", type=float, default=0.005)
    parser.add_argument("--heap-tolerance", type=int, default=wl.HEAP_TOLERANCE)
    parser.add_argument("--standard", choices=("both", "PAL", "NTSC"), default="both")
    parser.add_argument("--summary", default=None)
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    duration = (args.hours * 3600) if args.hours else PROFILE_SECONDS[args.profile]
    steady_seconds = 60 * (args.steady_minutes or STEADY_MINUTES[args.profile])
    path = wl.summary_path("wifi-stream-soak", args.summary)
    summary: dict = {"profile": args.profile, "seconds": duration, "phases": [], "heap": []}
    original = ws.current_standard(api)
    command_interface = None
    palette = None
    failure = skipped = ""
    try:
        ws.require_wifi(api, address)
        standards = ws.standards(api, args.standard)
        sound_standard = original if original in standards else standards[0]
        if sound_standard != original:
            ws.set_standard(api, sound_standard)
        summary["version"] = api.version()
        command_interface = api.configs.current(ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE)
        api.configs.set(ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE, "Enabled")
        ws.load_fixture(api, ws.MODE_BARS)
        palette = ws.uci_palette(uci_lib.Uci(api.machine), ws.CTRL_GET_PALETTE)
        iteration = 0
        started = time.monotonic()
        for sound in ws.LONG_RUN_SOUND:
            detail(f"steady part with {sound}")
            summary["phases"].append(steady(api, args, address, sound_standard, steady_seconds, sound=sound))
        modes_seconds = time.monotonic() - started
        while True:
            standard = standards[iteration % len(standards)]
            if standard != ws.current_standard(api):
                ws.set_standard(api, standard)
            detail(f"iteration {iteration + 1}: {standard}, {(time.monotonic() - started) / 60:.0f} min in")
            summary["phases"].append(steady(api, args, address, standard, steady_seconds))
            summary["phases"].append(cycles(api, args, address, standard))
            reading = api.machine.heap()
            summary["heap"].append({"iteration": iteration + 1, "free": reading and reading["free"],
                                    "min_ever_free": reading and reading["min_ever_free"]})
            wl.write_summary(path, summary)
            iteration += 1
            per_iteration = (time.monotonic() - started - modes_seconds) / iteration
            remaining = duration - (time.monotonic() - started)
            if remaining < per_iteration:
                if remaining > 0:
                    # Fill the time left by whole iterations, allowing for stream setup.
                    summary["phases"].append(steady(api, args, address, standard, remaining,
                                                    deadline=started + duration))
                break
        summary["iterations"] = iteration
        summary["elapsed_s"] = time.monotonic() - started
        summary["refused_at_end"] = released(api, address)
        judge(summary, args)
        summary["passed"] = True
    except ws.Unsupported as exc:
        skipped = str(exc)
    except (Failure, OSError) as exc:
        failure = format_exception(exc)
        summary["passed"], summary["failure"] = False, failure
    finally:
        if palette is not None:
            ws.restore_step("restore the palette", lambda: ws.uci_palette(
                uci_lib.Uci(api.machine), ws.CTRL_SET_PALETTE, palette))
        if command_interface is not None:
            ws.restore_step("restore the command interface", lambda: api.configs.set(
                ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE, command_interface))
        if original is not None and original != ws.current_standard(api):
            ws.restore_step("restore the video standard", lambda: ws.set_standard(api, original))
        wl.write_summary(path, summary)
        detail(f"summary written to {path}")
    return ws.close_suite(SUITE, (suite_ok, suite_fail, suite_skip), failure, skipped)


if __name__ == "__main__":
    raise SystemExit(main())
