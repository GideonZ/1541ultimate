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

for where in (("e2e", "lib"), ("e2e", "network"), ("soak", "network"), ("e2e", "av")):
    sys.path.insert(0, bootstrap.directory(*where))

import stream_receiver as sr  # noqa: E402
import stream_routing_test as routing  # noqa: E402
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


CASES = (
    ("stream-routing chooses the Ethernet entries by their labels", case_routing_menu),
    ("the menu suite presses one key in the destination box and none to stop", case_menu_keys),
    ("the menu suite leaves flash and RAM as each was", case_menu_settings),
    ("a frame with lines missing needs a lost packet as its reason", case_partial_frames),
    ("the System Mode is read as it is", case_system_mode),
    ("a failed stop fails the suite and stops nothing less", case_failed_stop),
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
