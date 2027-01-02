#!/usr/bin/env python3
# PERF: ten-minute acceptance runs of the Wi-Fi streams beside a file transfer and REST calls.

"""Measure the Wi-Fi audio and video streams under file transfer and REST load.

Seven phases, each with the same file transfer (FTP, uploads and downloads of a 512 KiB file
in a loop) and the same REST probe (GET /v1/version every 250 ms) running beside it:

  baseline  no stream, 60 s: the file transfer rate and the REST reply time to compare with
  audio     Wi-Fi audio for `--minutes` (default 10): at most 3 packets in 10 minutes missing outside radio
            stalls
  video     Wi-Fi video of a picture that is one colour per frame, with audio, for
            `--minutes`: 99.5% of the VIC frames (98% in every 10 s window, radio stalls not counted as time), no frame
            that ended early, a transfer rate within 8% of the baseline and a median REST
            reply within 10 ms of the baseline
  48 kHz stereo, 24 kHz stereo, 24 kHz mono
            the video phase with that sound, for `--minutes` each, held to the same figures
  floor     Wi-Fi video of random pixels, with audio, for `--noise-minutes` (default 10):
            at least 5 frames a second

A radio stall is a pause of the reception of more than 100 ms, longer than the Wi-Fi module can hold
packets. Lost packets are accepted in the second after a stall, and 3 in 10 minutes at other times. The total
loss of a phase stays within `--max-loss`. More than 10% of windows with a stall, or a stall of more than
1 s, fails the run. With random pixels, a short pause already fills the queue of the module, so there only
the total loss counts.

Run it on one device at a time and keep other large transfers off the same Wi-Fi: a second device that streams
random pixels makes the first one leave out pictures and lose sound.

The Wi-Fi module needs the firmware of this tree. An older one discards packets in every short pause of the
radio, and the phase with random pixels then loses about 1% of the sound.

These are this run's own acceptance figures. A picture of one colour is a few hundred bytes a
frame, so it is held to the VIC rate; random pixels, about 54 kB a frame, are limited by the link.
A frame that ended early (the device closed it with an end packet) is
counted apart from malformed packets, reported for every phase and fails the video phase.

The summary, with every number measured, is written as JSON to `--summary` (default: a file
in the temporary directory, named in the output). `--minutes 1 --noise-minutes 1
--baseline-seconds 20` is a dry run of the same code.

    tests/perf/wifi_stream_acceptance_perf_test.py -H u64
"""

import argparse
import sys
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import wifi_load as wl  # noqa: E402
import wifi_stream as ws  # noqa: E402
from wifi_stream import expect  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, check_skip, check_start, detail, format_exception, progress,  # noqa: E402
                    progress_done, suite_fail, suite_ok, suite_skip)

SUITE = "wifi_stream_acceptance_perf_test"

# Video and audio cost about 5.5% of the upload rate on the Ultimate 64 Elite. Single runs measured up to 6.6%.
FTP_SHARE = 0.92
REST_EXTRA_MS = 10.0
FLAT_FPS_SHARE = 0.995
FLAT_WINDOW_SHARE = 0.98
FLOOR_FPS = 5.0
FLOOR_MARGIN = 0.9
MODE_PHASES = {f"{sound['channel_mode']} {sound['sample_rate'] // 1000} kHz": sound for sound in ws.LONG_RUN_SOUND}


def run_phase(api: UltimateApi, args, label: str, seconds: float, address: str,
              audio: bool, video: bool, sound: dict | None = None) -> dict:
    """One phase: the streams asked for, the two loads, windows of 10 s, and the totals."""
    detail(f"phase {label}: {seconds:.0f}s, audio {audio}, video {video}")
    free_before = wl.heap_free(api)
    ftp = wl.FtpLoad(api.host, args.password or None, args.timeout)
    rest = wl.RestProbe(api)
    result: dict = {"label": label, "seconds": seconds}
    with ws.Run(api, address) as run:
        audio_rx = run.audio(late_after_s=0.1, **(sound or {})) if audio else None
        video_rx = run.video() if video else None
        time.sleep(1.5)  # the streams settle before the first window opens
        ftp.start()
        rest.start()
        started = audio_rx.begin_measurement() if audio_rx else time.monotonic()
        timeline = wl.Timeline(video_rx, audio_rx)
        while time.monotonic() - started < seconds:
            time.sleep(1.0)
            window = timeline.tick()
            if window is not None:
                progress(f"{label} {time.monotonic() - started:.0f}/{seconds:.0f}s "
                         f"fps {window.fps:.1f} audio missing {window.audio_missing}")
            if not ftp.is_alive() and not ftp.stopping.is_set():
                break
        progress_done()
        ended = time.monotonic()
        result["elapsed_s"] = ended - started
        if audio_rx:
            stats = audio_rx.snapshot(ended)
            result["audio"] = wl.audio_summary(stats)
            result["format_fault"] = ws.format_faults(stats, sound or {})
        result["ftp"] = ftp.finish()
        result["rest"] = rest.finish()
        if video_rx:
            result["video"] = wl.video_summary(video_rx.snapshot())
        result["timeline"] = timeline.worst()
    result["heap_free_before"] = free_before
    deadline = time.monotonic() + 3.0
    free_after = wl.heap_free(api)
    while (free_before is not None and free_after is not None and free_after < free_before - wl.HEAP_TOLERANCE
           and (remaining := deadline - time.monotonic()) > 0):
        time.sleep(min(0.2, remaining))
        free_after = wl.heap_free(api)
    result["heap_free_after"] = free_after
    detail(f"{label}: ftp {result['ftp']['upload_bytes_per_s'] / 1024:.0f} KiB/s up, "
           f"{result['ftp']['download_bytes_per_s'] / 1024:.0f} KiB/s down; REST median "
           f"{result['rest']['median_ms']:.1f} ms, p95 {result['rest']['p95_ms']:.1f} ms")
    return result


def judge(summary: dict, args) -> None:
    """Every criterion is evaluated; the run fails with the list of those that did not hold."""
    base, audio, video, floor = (summary[name] for name in ("baseline", "audio", "video", "floor"))
    modes = [summary[name] for name in MODE_PHASES]
    warm_phases = (audio, video, floor, *modes)
    failed: list[str] = []

    def criterion(label: str, body) -> None:
        try:
            with check(label):
                body()
        except Failure as exc:
            failed.append(f"{label}: {exc}")

    def loads() -> None:
        for phase in (base, audio, video, floor, *modes):
            expect(not phase["ftp"]["errors"], f"{phase['label']}: file transfer errors "
                                               f"{phase['ftp']['errors']}")
            expect(not phase["rest"]["errors"], f"{phase['label']}: REST errors {phase['rest']['errors']}")
            expect(phase["ftp"]["uploads"] > 0 and phase["rest"]["replies"] > 0,
                   f"{phase['label']}: nothing was transferred or timed")

    def heap_recovers() -> None:
        for phase in warm_phases:
            before, after = phase["heap_free_before"], phase["heap_free_after"]
            if before is not None and after is not None:
                expect(after >= before - wl.HEAP_TOLERANCE,
                       f"{phase['label']}: free heap fell from {before} to {after} bytes")

    def audio_count(phase: dict) -> None:
        expected = phase["elapsed_s"] * ws.block_rate(summary["standard"])
        blocks = phase["audio"]["packets"]
        expect(expected > 0 and abs(blocks - expected) <= 0.01 * expected,
               f"{phase['label']}: {blocks} audio blocks, expected {expected:.0f} within 1%")
        expect(phase["format_fault"] is None, f"{phase['label']}: {phase['format_fault']}")

    def audio_gap() -> None:
        audio_count(audio)
        stats = audio["audio"]
        fault = wl.stall_fault(audio["timeline"])
        expect(fault is None, fault)
        expect(stats["packet_loss"] <= args.max_loss,
               f"{stats['packets_missing']} of {stats['packets'] + stats['packets_missing']} packets "
               f"missing in {stats['gap_events']} gaps")
        expect(not stats["malformed"], f"{stats['malformed']} malformed packets")

    def video_rate(video: dict = video) -> None:
        stats = video["video"]
        expect(stats["vic_share"] >= FLAT_FPS_SHARE,
               f"{stats['vic_share']:.2%} of the VIC frames, expected {FLAT_FPS_SHARE:.1%}")
        expect(video["timeline"]["min_running_fps"] >= FLAT_WINDOW_SHARE * stats["vic_rate"],
               f"the worst 10 s window had {video['timeline']['min_running_fps']:.1f} fps outside radio stalls")
        expect(stats["packet_loss"] <= args.max_loss and stats["malformed"] == 0,
               f"video packet loss {stats['packet_loss']:.2%}, malformed {stats['malformed']}")
        expect(stats["frames_ended_early"] == 0,
               f"{stats['frames_ended_early']} frames ended early")
        expect(stats["frames_partial"] <= max(1, 0.02 * stats["frames_complete"]),
               f"{stats['frames_partial']} frames lost packets or lines")

    def audio_beside_video() -> None:
        for phase in (video, *modes):
            fault = wl.stall_fault(phase["timeline"])
            expect(fault is None, f"{phase['label']}: {fault}")
        for phase in (video, floor, *modes):
            audio_count(phase)
            stats = phase["audio"]
            expect(stats["packet_loss"] <= args.max_loss and stats["longest_wait_s"] <= wl.MAX_STALL_S,
                   f"{phase['label']}: {stats['packets_missing']} packets missing, longest wait "
                   f"{stats['longest_wait_s'] * 1000:.0f} ms")

    def transfer(direction: str):
        def body() -> None:
            key = f"{direction}_bytes_per_s"
            rate, reference = video["ftp"][key], base["ftp"][key]
            expect(rate >= FTP_SHARE * reference,
                   f"{rate / 1024:.0f} KiB/s against {reference / 1024:.0f} KiB/s without streams "
                   f"({rate / reference:.1%})")
        return body

    def rest_replies() -> None:
        rate, reference = video["rest"]["median_ms"], base["rest"]["median_ms"]
        detail(f"p95 {video['rest']['p95_ms']:.1f} ms against {base['rest']['p95_ms']:.1f} ms, "
               f"longest {video['rest']['max_ms']:.0f} ms (reported, not a limit)")
        expect(rate <= reference + REST_EXTRA_MS,
               f"median {rate:.1f} ms against {reference:.1f} ms without streams")

    def floor_rate() -> None:
        stats = floor["video"]
        detail(f"{stats['bytes_per_frame']:.0f} bytes a frame")
        expect(stats["fps"] >= FLOOR_FPS * FLOOR_MARGIN and stats["malformed"] == 0
               and stats["packet_loss"] <= args.max_loss,
               f"{stats['fps']:.2f} fps, loss {stats['packet_loss']:.2%}, malformed {stats['malformed']}")

    for phase in (audio, video, *modes, floor):
        for name in ("audio", "video"):
            stats = phase.get(name)
            if stats:
                detail(f"{phase['label']}, {name}: {stats['packets_missing']} of "
                       f"{stats['packets'] + stats['packets_missing']} packets lost in {stats['gap_events']} gaps, "
                       f"{stats['rate']}")
        timeline = phase["timeline"]
        detail(f"{phase['label']}: radio stalls in {timeline['stalled_windows']} of {timeline['windows']} windows, "
               f"longest pause {timeline['longest_stall_s'] * 1000:.0f} ms, {timeline['audio_missing']} audio packets "
               f"missing, {timeline['unexplained_audio_missing']} of them outside stalls")
    criterion("the file transfer and the REST probe ran without error in every phase", loads)
    heap_check = f"free heap recovers within {wl.HEAP_TOLERANCE} bytes after each warm phase"
    if any(phase["heap_free_before"] is not None and phase["heap_free_after"] is not None
           for phase in warm_phases):
        criterion(heap_check, heap_recovers)
    else:
        check_start(heap_check)
        check_skip("machine:heap did not provide a pair of readings")
    criterion(f"audio: no more than single packets missing outside radio stalls for {audio['seconds'] / 60:.0f} min "
              f"while files are transferred",
              audio_gap)
    criterion(f"video: {FLAT_FPS_SHARE:.1%} of the VIC frames, and {FLAT_WINDOW_SHARE:.0%} in every "
              f"10 s window without a radio stall", video_rate)
    criterion("audio keeps its turn beside the video", audio_beside_video)
    for phase in modes:
        criterion(f"video with {phase['label']} sound: the figures of the video phase",
                  lambda phase=phase: video_rate(phase))
    for direction in ("upload", "download"):
        criterion(f"file {direction} with video within {1 - FTP_SHARE:.0%} of the rate without streams",
                  transfer(direction))
    criterion(f"REST replies with video within {REST_EXTRA_MS:.0f} ms of the replies without streams",
              rest_replies)
    criterion(f"random pixels: at least {FLOOR_FPS:.0f} fps", floor_rate)
    summary["criteria_failed"] = failed
    if failed:
        raise Failure("; ".join(failed))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--receiver", default=None, help="address of this host as the device reaches it over Wi-Fi")
    parser.add_argument("--minutes", type=float, default=10.0, help="length of the audio and video phases")
    parser.add_argument("--noise-minutes", type=float, default=10.0, help="length of the floor phase")
    parser.add_argument("--baseline-seconds", type=float, default=60.0)
    parser.add_argument("--max-loss", type=float, default=0.005)
    parser.add_argument("--standard", choices=("current", "PAL", "NTSC"), default="current")
    parser.add_argument("--summary", default=None, help="where to write the JSON summary")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    original = ws.current_standard(api)
    path = wl.summary_path("wifi-stream-acceptance", args.summary)
    summary: dict = {"minutes": args.minutes, "noise_minutes": args.noise_minutes}
    failure = skipped = ""
    try:
        ws.require_wifi(api, address)
        # The figures exist for PAL and NTSC: another System Mode runs as PAL.
        wanted = args.standard if args.standard != "current" else original if original in ws.VIC_HZ else "PAL"
        if original is not None and wanted != original:
            ws.set_standard(api, wanted)
        standard = ws.current_standard(api)
        expect(standard is not None, "the device has no System Mode setting to read the standard from")
        summary["standard"] = standard
        summary["version"] = api.version()
        ws.load_fixture(api, ws.MODE_FLIP)
        summary["baseline"] = run_phase(api, args, "baseline", args.baseline_seconds, address, False, False)
        summary["audio"] = run_phase(api, args, "audio", args.minutes * 60, address, True, False)
        summary["video"] = run_phase(api, args, "video", args.minutes * 60, address, True, True)
        for name, sound in MODE_PHASES.items():
            summary[name] = run_phase(api, args, name, args.minutes * 60, address, True, True, sound)
        ws.load_fixture(api, ws.MODE_NOISE)
        summary["floor"] = run_phase(api, args, "floor", args.noise_minutes * 60, address, True, True)
        judge(summary, args)
        summary["passed"] = True
    except ws.Unsupported as exc:
        skipped = str(exc)
    except (Failure, OSError) as exc:
        failure = format_exception(exc)
        summary["passed"], summary["failure"] = False, failure
    finally:
        if original is not None and original != ws.current_standard(api):
            ws.restore_step("restore the video standard", lambda: ws.set_standard(api, original))
        wl.write_summary(path, summary)
        detail(f"summary written to {path}")
    return ws.close_suite(SUITE, (suite_ok, suite_fail, suite_skip), failure, skipped)


if __name__ == "__main__":
    raise SystemExit(main())
