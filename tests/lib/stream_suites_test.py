#!/usr/bin/env python3
"""Unit test for what the stream suites do on a device, against a fake menu and fake settings: which
Streams entry they choose, the keys they press, and that the menu suite puts the settings back."""

from __future__ import annotations

import contextlib
import io
import sys
from pathlib import Path
from types import SimpleNamespace

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

for where in (("e2e", "lib"), ("e2e", "network"), ("soak", "network"), ("e2e", "av"), ("perf",)):
    sys.path.insert(0, bootstrap.directory(*where))

import stream_compare as sc  # noqa: E402
import stream_receiver as sr  # noqa: E402
import stream_routing_test as routing  # noqa: E402
import wifi_stream_acceptance_perf_test as acceptance  # noqa: E402
import wifi_stream_equal_test as equal  # noqa: E402
import wifi_stream_menu_test as menu  # noqa: E402
import wifi_stream_test as streams  # noqa: E402
from report import Failure, check, suite_fail, suite_ok  # noqa: E402

NAME = "stream_suites_test"


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


@contextlib.contextmanager
def patched(module, **values):
    original = {name: getattr(module, name) for name in values}
    try:
        for name, value in values.items():
            setattr(module, name, value)
        yield
    finally:
        for name, value in original.items():
            setattr(module, name, value)


class FakeBrowser:
    """The Streams menu with every stream off. `log` holds the entry chosen, which the real browser also
    presses ENTER on, and every key pressed after that."""

    ENTRIES = ("VIC Stream", "Debug Stream", "Audio Stream", "VIC Stream (WiFi)", "Audio Stream (WiFi)")

    def __init__(self, log: list, entries: list[str] | None = None) -> None:
        self.log = log
        self.entries = entries or list(self.ENTRIES)
        self.backend = SimpleNamespace(ensure_ready=lambda: None,
                                       machine=SimpleNamespace(page_up_key="PAGE_UP", page_down_key="PAGE_DOWN"))
        self.page = None

    def open_task_menu(self):
        return ["Streams", "Developer"]

    def rows(self):
        return []

    def wait_for_overlay(self, _before):
        return list(self.entries)

    def choose_overlay_item(self, labels, label, *, seek=True):
        expect(label in labels, f"no {label!r} in {labels}")
        if label not in ("Streams", "Developer"):
            self.log.append(("chosen", label))

    def press(self, key):
        if key.startswith("PAGE"):
            self.page = key
        elif self.page and key == "ENTER":
            self.log.append(("chosen", self.entries[0 if self.page == "PAGE_UP" else -1]))
            self.page = None
        else:
            self.log.append(("key", key))

    def screen(self):
        return "Send to..."

    def wait_for_text(self, _text):
        pass

    def press_popup_button(self, key):
        self.log.append(("key", key))

    def wait_until_gone(self, _text):
        pass

    def close(self):
        pass


def case_routing_menu() -> None:
    log: list = []
    api = SimpleNamespace(host="device", rest=SimpleNamespace(password=None, timeout=1),
                          streams=SimpleNamespace(stop=lambda _stream: None),
                          configs=SimpleNamespace(current=lambda _store, _item: "239.0.1.64:11000"))
    sock = SimpleNamespace(close=lambda: None)
    with patched(routing, make_browser=lambda *_: FakeBrowser(log), receiver=lambda *_: (sock, 0),
                 expect_silence=lambda *_: None, expect_stream=lambda *_: "", collect=lambda *_: None), \
            contextlib.redirect_stdout(io.StringIO()):
        routing.menu_controls(api, "wired", None, "local")
    chosen = [value for kind, value in log if kind == "chosen"]
    for stream, label in (("video", "VIC Stream"), ("audio", "Audio Stream")):
        expect(chosen.count(label) == 3, f"{stream}: chose {chosen}")
    expect(not [label for label in chosen if "WiFi" in label], f"chose a Wi-Fi entry: {chosen}")


def case_menu_keys() -> None:
    for stream, label in menu.LABEL.items():
        for stop, entries, keys in ((False, FakeBrowser.ENTRIES, ["ENTER"]), (True, [f"# {label}"], [])):
            log: list = []
            api = SimpleNamespace(host="device", rest=SimpleNamespace(password=None, timeout=1))
            with patched(menu, make_browser=lambda *_, log=log, entries=entries: FakeBrowser(log, entries)):
                menu.choose(api, stream, stop)
            expect([value for kind, value in log if kind == "key"] == keys,
                   f"{stream} {'stop' if stop else 'start'}: {log}")


class FakeConfigs:
    """The settings store in RAM and in flash. A save writes only a store that was changed since the
    last one, as the firmware does."""

    def __init__(self, ram: dict, flash: dict) -> None:
        self.ram, self.flash, self.stale = dict(ram), dict(flash), ram != flash

    def category(self, _store):
        return dict(self.ram)

    def current(self, _store, item):
        return self.ram[item]

    def set(self, _store, item, value):
        self.ram[item] = value
        self.stale = True

    def load_from_flash(self, store):
        expect(store == menu.STORE, f"loaded {store!r}")
        self.ram, self.stale = dict(self.flash), False

    def save_to_flash(self, store):
        expect(store == menu.STORE, f"saved {store!r}")
        if self.stale:
            self.flash, self.stale = dict(self.ram), False


FLASH = {"Stream VIC to": "239.0.1.64:11000", "WiFi Stream VIC to": "", "WiFi Stream Audio to": "",
         "WiFi Audio Channels": "Auto", "WiFi Audio Sample Rate": "48 kHz"}
# What the user had changed and not saved.
RAM = {**FLASH, "Stream VIC to": "10.9.8.7", "WiFi Audio Channels": "Stereo"}


def menu_run(body) -> FakeConfigs:
    configs = FakeConfigs(RAM, FLASH)
    api = SimpleNamespace(configs=configs)
    argv = sys.argv
    sys.argv = ["menu", "-H", "device"]
    try:
        with patched(menu, UltimateApi=lambda *_: api, run_cases=lambda _api, _address: body(configs),
                     suite_ok=lambda *_: None, suite_fail=lambda *_: None), \
                patched(menu.ws, require_wifi=lambda *_: None, receiver_address=lambda *_: "host",
                        stop_stream=lambda *_: None), contextlib.redirect_stdout(io.StringIO()):
            menu.main()
    finally:
        sys.argv = argv
    return configs


def test_settings(configs: FakeConfigs) -> None:
    """What the suite does: settings over REST, then a start from the menu, which writes the store."""
    configs.set(menu.STORE, "WiFi Stream VIC to", "239.0.1.64:11000")
    configs.set(menu.STORE, "WiFi Audio Sample Rate", "24 kHz")
    configs.flash, configs.stale = dict(configs.ram), False


def fails_midway(configs: FakeConfigs) -> None:
    test_settings(configs)
    configs.set(menu.STORE, "WiFi Audio Channels", "Mono")
    raise Failure("in the middle")


def case_menu_settings() -> None:
    for label, body in (("a run that passes", test_settings), ("a run that fails", fails_midway),
                        ("a run that fails before a menu start", lambda _configs: fails_midway_early())):
        configs = menu_run(body)
        expect(configs.flash == FLASH, f"{label}: flash holds {configs.flash}")
        expect(configs.ram == RAM, f"{label}: RAM holds {configs.ram}")


def fails_midway_early() -> None:
    raise Failure("before anything")


def case_partial_frames() -> None:
    """The loss of packets has a limit of its own. The device is at fault for a frame that has lines missing
    although every packet arrived."""
    context = streams.Context(None, "192.0.2.1", 0.01, 0.5, "PAL")
    for partial, missing, fine in ((8, 0, False), (8, 5, False), (8, 40, True), (1, 0, True)):
        stats = sr.VideoStats(datagrams=5000, frames_complete=136, frames_partial=partial)
        stats.heights[272] = 136
        stats.sequence.received, stats.sequence.missing = 5000, missing
        stats.first_complete_time, stats.last_complete_time = 0.0, 135 / 50
        try:
            streams.video_health(context, stats, "noise", 40.0)
            passed = True
        except Failure as exc:
            passed = False
            expect(f"{partial} frames" in str(exc), f"another failure: {exc}")
        expect(passed == fine, f"{partial} partial frames with {missing} packets missing: passed {passed}")


def case_system_mode() -> None:
    for mode in ("PAL", "NTSC", "PAL-60", "NTSC-50/L"):
        api = SimpleNamespace(configs=SimpleNamespace(current=lambda *_, mode=mode: mode))
        got = menu.ws.current_standard(api)
        expect(got == mode, f"System Mode {mode!r} is read as {got!r}")


def case_failed_stop() -> None:
    """A stop that the device refuses, or that gets no answer, fails the suite, and the others still run."""
    api = SimpleNamespace(target=SimpleNamespace(video_group="239.0.1.64"))
    for answer in ((500, "broken"), OSError("reset")):
        calls: list = []

        def call(_api, stream, command, calls=calls, answer=answer, **_params):
            calls.append((stream, command))
            if not command.startswith("stop"):
                return 200, ""
            if isinstance(answer, OSError):
                raise answer
            return answer

        verdict: list = []
        report = (lambda *_: verdict.append("ok"), lambda _suite, why: verdict.append(why), lambda *_: None)
        with patched(menu.ws, call_stream=call), contextlib.redirect_stdout(io.StringIO()):
            with menu.ws.Run(api, "127.0.0.1") as run:
                run.audio()
                run.video()
            code = menu.ws.close_suite("suite", report)
        expect(sorted(calls)[1::2] == [("audio", "stop_wifi"), ("video", "stop_wifi")], f"calls {calls}")
        expect(code == 1 and verdict == ["not restored: stop Wi-Fi audio, stop Wi-Fi video"],
               f"a failed stop: exit code {code}, {verdict}")


def case_repeat_once() -> None:
    """A limit is judged twice; a wrong sample or picture at once."""
    for results, passes in (((True,), True), ((False, True), True), ((False, False), False)):
        left = iter(results)
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                menu.ws.repeat_once(lambda limit, left=left: limit(next(left), "a pause"))
        except Failure:
            expect(not passes, f"limits {results} failed")
        else:
            expect(passes and next(left, None) is None, f"limits {results}: passed, or not measured enough")
    taken: list = []

    def wrong(_limit) -> None:
        taken.append(1)
        raise Failure("a wrong sample")

    with contextlib.suppress(Failure):
        menu.ws.repeat_once(wrong)
    expect(len(taken) == 1, f"a wrong sample was measured {len(taken)} times")


def case_equal_loss_limit() -> None:
    for sent, lost, should_pass in ((100, 1, True), (100, 3, True), (100, 4, False),
                                    (1000, 5, True), (1000, 6, False)):
        result = sc.Comparison("pictures", compared=sent - lost, received=sent - lost, sent=sent, lost=lost)
        failures = []
        equal.judge(result, lambda ok, reason: None if ok else failures.append(reason))
        expect((not failures) == should_pass, f"{lost} of {sent} packets lost: {failures}")


def case_acceptance_heap() -> None:
    phase = {
        "label": "test", "seconds": 1, "elapsed_s": 1, "heap_free_before": 100000, "heap_free_after": 100000,
        "ftp": {"errors": [], "uploads": 1, "upload_bytes_per_s": 1, "download_bytes_per_s": 1},
        "rest": {"errors": [], "replies": 1, "median_ms": 1, "p95_ms": 1, "max_ms": 1},
        "audio": {"packets": 125, "packet_loss": 0, "malformed": 0, "longest_wait_s": 0, "packets_missing": 0,
                  "gap_events": 0, "rate": ""},
        "video": {"vic_share": 1, "vic_rate": 50, "fps": 50, "packet_loss": 0, "malformed": 0,
                  "frames_ended_early": 0, "frames_partial": 0, "frames_complete": 50, "bytes_per_frame": 1000,
                  "packets_missing": 0, "packets": 50, "gap_events": 0, "rate": ""},
        "timeline": dict.fromkeys(("stalled_windows", "windows", "longest_stall_s", "audio_missing",
                                   "unexplained_audio_missing"), 0),
        "format_fault": None,
    }
    phase["timeline"]["min_running_fps"] = 50
    summary = {name: dict(phase, label=name) for name in ("baseline", "audio", "video", "floor",
                                                        *acceptance.MODE_PHASES)}
    summary["standard"] = "PAL"
    summary["baseline"]["heap_free_after"] = 50000
    args = SimpleNamespace(max_loss=0.005)
    with patched(acceptance.wl, stall_fault=lambda _: None), contextlib.redirect_stdout(io.StringIO()):
        with patched(acceptance, check=contextlib.nullcontext, detail=lambda _: None):
            acceptance.judge(summary, args)
            summary["video"]["heap_free_after"] = 67000
            try:
                acceptance.judge(summary, args)
            except Failure as exc:
                expect("67000" in str(exc) and len(summary["criteria_failed"]) == 1, str(exc))
            else:
                raise Failure("a loss of 33000 bytes passed acceptance")


def case_acceptance_heap_polling() -> None:
    api = SimpleNamespace(host="fake")
    args = SimpleNamespace(password=None, timeout=1)
    ftp = SimpleNamespace(start=lambda: None, finish=lambda: dict(upload_bytes_per_s=1, download_bytes_per_s=1))
    rest = SimpleNamespace(start=lambda: None, finish=lambda: dict(median_ms=1, p95_ms=1))
    timeline = SimpleNamespace(worst=lambda: {})
    for recover_after in (0.4, 4.0):
        clock = 0.0
        readings = []

        def sleep(seconds):
            nonlocal clock
            clock += seconds

        def heap(_api):
            readings.append(clock)
            return 100000 if clock == 0 or clock >= 1.5 + recover_after else 67000

        with (patched(acceptance, time=SimpleNamespace(sleep=sleep, monotonic=lambda: clock),
                      detail=lambda _: None, progress_done=lambda: None),
              patched(acceptance.ws, Run=lambda *_: contextlib.nullcontext()),
              patched(acceptance.wl, FtpLoad=lambda *_: ftp, RestProbe=lambda *_: rest,
                      Timeline=lambda *_: timeline, heap_free=heap)):
            result = acceptance.run_phase(api, args, "test", 0, "fake", False, False)
        after = result["heap_free_after"]
        expected = 100000 if recover_after < 3 else 67000
        elapsed = readings[-1] - readings[1]
        expect(after == expected and abs(elapsed - min(recover_after, 3)) < 0.21 and len(readings) > 2,
               f"heap after phase: {after} after {elapsed:.1f}s, expected {expected}")


def video_stats(frames: int, missing: int = 0, uncounted: int = 0) -> sr.VideoStats:
    """A flat picture, one packet a frame. `uncounted`: every so many frames the device leaves one out
    and does not count it."""
    receiver = sr.VideoReceiver()
    at = 0
    for number in range(frames):
        at += 2 if uncounted and number % uncounted == 0 else 1
        receiver._complete(sr.Frame(number, at / 50, index=number, height=272), at / 50)
    stats = receiver.snapshot()
    stats.sequence.received, stats.sequence.missing = frames - missing, missing
    stats.unexplained_missing = missing
    return stats


def case_small_faults() -> None:
    context = streams.Context(None, "192.0.2.1", 0.005, 0.25, "PAL")
    for uncounted, fine in ((0, True), (50, False)):
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                streams.every_vic_frame(video_stats(250, uncounted=uncounted), "flip")
        except Failure:
            expect(not fine, "a picture of every frame fails")
        else:
            expect(fine, "one frame in 50 left out uncounted passes")
    streams.RUN_LOSS.clear()
    with contextlib.redirect_stdout(io.StringIO()):
        for _ in range(3):      # each check is within the floor
            streams.loss_within_limits(context, video_stats(250, missing=2), "flip")
    try:
        streams.loss_over_the_run(context.max_loss)
    except Failure:
        pass
    else:
        raise Failure("one packet in 125 passes over three checks")
    finally:
        streams.RUN_LOSS.clear()


CASES = (
    ("stream-routing chooses the Ethernet entries by their labels", case_routing_menu),
    ("the menu suite presses one key in the destination box and none to stop", case_menu_keys),
    ("the menu suite leaves flash and RAM as each was", case_menu_settings),
    ("a frame with lines missing needs a lost packet as its reason", case_partial_frames),
    ("the System Mode is read as it is", case_system_mode),
    ("a failed stop fails the suite and stops nothing less", case_failed_stop),
    ("a limit a radio pause can break is judged twice, a wrong sample once", case_repeat_once),
    ("stream equality limits loss even when the content matches", case_equal_loss_limit),
    ("stream acceptance checks that the heap recovers", case_acceptance_heap),
    ("stream acceptance polls the heap for up to three seconds", case_acceptance_heap_polling),
    ("a frame left out uncounted and a small steady loss are found", case_small_faults),
)


def main() -> int:
    cli.device_free_arguments(__doc__)
    try:
        for label, case in CASES:
            with check(label):
                case()
    except Failure as exc:
        suite_fail(NAME, str(exc))
        return 1
    suite_ok(NAME)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
