"""Load and measurement for the Wi-Fi stream acceptance and soak runs.

The acceptance run asks for at most 3 audio packets missing in ten minutes while files are
transferred, video at its frame rate for ten minutes, both outside radio stalls, a file transfer within 8% of the
rate without streams and REST replies within 10 ms of the replies without streams. `FtpLoad` transfers
files, `RestProbe` times replies, and `Timeline` records what the receivers saw in windows,
so that a long run reports its worst window and not only its mean.
"""

from __future__ import annotations

import json
import statistics
import tempfile
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path

import ftp as ftp_lib
import stream_receiver as sr
from api import UltimateApi
from report import Failure, format_exception

TRANSFER_BYTES = 512 * 1024
TRANSFER_DIRECTORY = "Temp"
REST_PERIOD_S = 0.25
HEAP_TOLERANCE = 32768          # allowance for heap variation between stream phases


def percentile(values: list[float], fraction: float) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    return ordered[min(len(ordered) - 1, int(fraction * len(ordered)))]


class FtpLoad(threading.Thread):
    """Uploads and downloads a file of known content, one after the other, until stopped."""

    def __init__(self, host: str, password: str | None, timeout: float, name: str = "wifi_load.bin") -> None:
        super().__init__(name="ftp-load", daemon=True)
        self.host = host
        self.password = password
        self.timeout = timeout
        self.remote = name
        self.payload = bytes((i * 31 + 7) & 255 for i in range(TRANSFER_BYTES))
        self.stopping = threading.Event()
        self.uploads: list[float] = []     # bytes a second
        self.downloads: list[float] = []
        self.errors: list[str] = []

    def run(self) -> None:
        try:
            with ftp_lib.session(self.host, self.password, self.timeout, TRANSFER_DIRECTORY) as client:
                while not self.stopping.is_set():
                    started = time.monotonic()
                    ftp_lib.store(client, self.remote, self.payload)
                    self.uploads.append(len(self.payload) / (time.monotonic() - started))
                    started = time.monotonic()
                    got = ftp_lib.retrieve(client, self.remote)
                    self.downloads.append(len(got) / (time.monotonic() - started))
                    if got != self.payload:
                        self.errors.append(f"a download of {len(got)} bytes differs from what was uploaded")
                ftp_lib.delete_quietly(client, self.remote)
        except (Failure, OSError) as exc:
            self.errors.append(format_exception(exc))

    def finish(self) -> dict:
        self.stopping.set()
        self.join(self.timeout * 3 + 30)
        return {"uploads": len(self.uploads), "downloads": len(self.downloads),
                "upload_bytes_per_s": statistics.mean(self.uploads) if self.uploads else 0.0,
                "download_bytes_per_s": statistics.mean(self.downloads) if self.downloads else 0.0,
                "errors": self.errors[:5]}


class RestProbe(threading.Thread):
    """Times a cheap REST call every REST_PERIOD_S until stopped."""

    def __init__(self, api: UltimateApi) -> None:
        super().__init__(name="rest-probe", daemon=True)
        self.api = api
        self.stopping = threading.Event()
        self.millis: list[float] = []
        self.errors: list[str] = []

    def run(self) -> None:
        while not self.stopping.wait(REST_PERIOD_S):
            started = time.monotonic()
            try:
                self.api.version()
            except (Failure, OSError) as exc:
                self.errors.append(format_exception(exc))
                continue
            self.millis.append((time.monotonic() - started) * 1000.0)

    def finish(self) -> dict:
        self.stopping.set()
        self.join(30)
        return {"replies": len(self.millis), "median_ms": percentile(self.millis, 0.5),
                "p95_ms": percentile(self.millis, 0.95), "max_ms": max(self.millis, default=0.0),
                "errors": self.errors[:5]}


# A radio link can stop for a moment without a fault of the device. The Wi-Fi module holds packets for about
# 0.1 s, so a longer pause of the reception explains a loss and a shorter one does not.
RADIO_STALL_S = 0.1
MAX_STALL_S = 1.0
# With more stalled windows than this, the link is too poor to judge the device.
MAX_STALLED_SHARE = 0.1
# The radio also loses a single packet now and then, measured at 1 in 190,000 audio packets. One such packet in 20 windows
# is accepted, which is 3 of 75,000 packets in 10 minutes.
WINDOWS_PER_LOST_PACKET = 20


@dataclass
class Window:
    start: float
    seconds: float
    fps: float = 0.0
    audio_missing: int = 0
    audio_unexplained: int = 0
    audio_packets: int = 0
    paused_s: float = 0.0
    longest_audio_wait_s: float = 0.0
    longest_frame_gap_s: float = 0.0

    @property
    def stall_s(self) -> float:
        """Longest pause of the reception. Audio has the shorter packet interval, so it decides when it runs."""
        return self.longest_audio_wait_s if self.audio_packets else self.longest_frame_gap_s

    @property
    def running_fps(self) -> float:
        """The frame rate of the time without pauses."""
        return self.fps * self.seconds / max(self.seconds - self.paused_s, 0.1)


@dataclass
class Timeline:
    """Windows of one run, closed by `tick` calls at least a window apart."""

    video: sr.VideoReceiver | None
    audio: sr.AudioReceiver | None
    seconds: float = 10.0
    windows: list[Window] = field(default_factory=list)
    _mark: float = field(default_factory=time.monotonic)
    _frames: int = 0
    _audio: sr.AudioStats = field(default_factory=sr.AudioStats)

    def __post_init__(self) -> None:
        if self.video:
            self._frames = self.video.snapshot().frames_complete
            self.video.pop_window_gap()
        if self.audio:
            self._audio = self.audio.snapshot()
            self.audio.pop_window_gap()

    def tick(self, now: float | None = None) -> Window | None:
        now = time.monotonic() if now is None else now
        if now - self._mark < self.seconds:
            return None
        window = Window(self._mark, now - self._mark)
        if self.video:
            frames = self.video.snapshot().frames_complete
            window.fps = (frames - self._frames) / window.seconds
            window.longest_frame_gap_s = self.video.pop_window_gap()
            self._frames = frames
        if self.audio:
            stats, last = self.audio.snapshot(), self._audio
            window.audio_missing = stats.sequence.missing - last.sequence.missing
            window.audio_unexplained = stats.unexplained_missing - last.unexplained_missing
            window.audio_packets = stats.datagrams - last.datagrams
            window.paused_s = stats.paused_s - last.paused_s
            window.longest_audio_wait_s = self.audio.pop_window_gap()
            self._audio = stats
        self._mark = now
        self.windows.append(window)
        return window

    def worst(self) -> dict:
        """The worst figures of all windows."""
        windows = self.windows
        return {"windows": len(windows),
                "stalled_windows": sum(w.stall_s > RADIO_STALL_S for w in windows),
                "longest_stall_s": max((w.stall_s for w in windows), default=0.0),
                "min_running_fps": min((w.running_fps for w in windows), default=0.0),
                "audio_missing": sum(w.audio_missing for w in windows),
                "unexplained_audio_missing": sum(w.audio_unexplained for w in windows),
                "min_fps": min((w.fps for w in windows), default=0.0),
                "max_audio_missing": max((w.audio_missing for w in windows), default=0),
                "longest_audio_wait_s": max((w.longest_audio_wait_s for w in windows), default=0.0),
                "longest_frame_gap_s": max((w.longest_frame_gap_s for w in windows), default=0.0)}


def stall_fault(timeline: dict) -> str | None:
    """What is wrong with a run apart from short radio stalls: too much audio lost without a stall, or too many or too long stalls."""
    if timeline["unexplained_audio_missing"] > max(1, timeline["windows"] // WINDOWS_PER_LOST_PACKET):
        return (f"{timeline['unexplained_audio_missing']} of {timeline['audio_missing']} missing audio packets "
                f"did not follow a radio stall")
    if timeline["longest_stall_s"] > MAX_STALL_S:
        return f"no packet for {timeline['longest_stall_s'] * 1000:.0f} ms"
    if timeline["stalled_windows"] > MAX_STALLED_SHARE * timeline["windows"]:
        return f"radio stalls in {timeline['stalled_windows']} of {timeline['windows']} windows"
    return None


def video_summary(stats: sr.VideoStats) -> dict:
    return {"frames_complete": stats.frames_complete, "frames_partial": stats.frames_partial,
            "lines_lost": stats.lines_lost, "fps": stats.fps, "vic_rate": stats.vic_rate,
            "vic_share": stats.vic_share,
            "frames_skipped": stats.frames_skipped, "frames_ended_early": stats.frames_ended_early,
            "packets": stats.sequence.received,
            "packets_missing": stats.sequence.missing, "packet_loss": stats.packet_loss,
            "gap_events": stats.sequence.gap_events, "largest_gap_packets": stats.sequence.largest_gap,
            "rate": sr.rate_text(stats),
            "malformed": stats.malformed, "bytes_per_frame": stats.octets / max(1, stats.frames_complete),
            "heights": dict(stats.heights), "longest_frame_gap_s": stats.max_frame_gap_s}


def audio_summary(stats: sr.AudioStats) -> dict:
    return {"packets": stats.sequence.received, "packets_missing": stats.sequence.missing,
            "gap_events": stats.sequence.gap_events, "largest_gap_packets": stats.sequence.largest_gap,
            "packet_loss": stats.packet_loss, "malformed": stats.malformed,
            "blocks_per_s": stats.block_rate, "datagrams": stats.datagrams, "mono_packets": stats.mono_packets,
            "rate": sr.rate_text(stats), "longest_wait_s": stats.max_interarrival_s,
            "late_packets": stats.late_packets, "rms": stats.rms}


def heap_free(api: UltimateApi) -> int | None:
    """Free heap in bytes, or None when the firmware has no machine:heap."""
    reading = api.machine.heap()
    return None if reading is None else reading["free"]


def summary_path(name: str, requested: str | None) -> Path:
    if requested:
        return Path(requested)
    return Path(tempfile.gettempdir()) / f"{name}-{time.strftime('%Y%m%d-%H%M%S')}.json"


def write_summary(path: Path, summary: dict) -> None:
    path.write_text(json.dumps(summary, indent=2, sort_keys=True, default=str) + "\n")
