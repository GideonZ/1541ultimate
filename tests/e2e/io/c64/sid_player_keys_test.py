#!/usr/bin/env python3
"""E2E: the keys of the SID player while a tune plays.

The advanced player of the SID player cartridge (software/6502/sidcrt/player/advanced/
keyboard.asm) scans the keyboard matrix itself, so the keys go through `machine:input` with
the menu closed, which puts them in the C64's keyboard matrix. The tune is a PSID with three
songs whose init (sid_player_keys.asm) records the song it was called with and how often,
and whose play counts its calls:

- a number key selects that song: init is called again with it, and the info screen shows
  it on the SONG line ("2 / 3");
- + and - step through the songs, and wrap around at the first and the last;
- a number beyond the last song does nothing;
- space pauses the tune: play is no longer called, until space resumes it. On an Ultimate 64
  the player has the firmware close the SID channels of the mixer (CTRL_CMD_PAUSE_TUNE),
  elsewhere it turns the volume of the SIDs off; both leave play uncalled;
- the song keys do nothing while the tune is paused;
- holding <- fast forwards: play is called many times more often, until the key is released.

Runs on every target. On a cartridge target the keys go to the computer the cartridge is
plugged into, and the tune and the memory to the cartridge.
"""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli                                            # noqa: E402
import targets                                        # noqa: E402
from api import UltimateApi                           # noqa: E402
from assembler import assemble                        # noqa: E402
from report import (Failure, check, detail,           # noqa: E402
                    format_exception, suite_fail, suite_ok, teardown_step)
from sid_header_test import psid, refusal             # noqa: E402
from sid_top_of_memory_test import (                  # noqa: E402
    MIN_CALLS_PER_WINDOW, SCREEN_BYTES, screen_address, screen_text)

SUITE = "sid_player_keys_test"

PROGRAM = Path(__file__).resolve().parent / "sid_player_keys.asm"
LOAD_ADDRESS = 0x1000
CALLS_ADDRESS = 0x1080
SONG_ADDRESS = 0x1082
INITS_ADDRESS = 0x1083
SONGS = 3

# How long the player gets to start the tune, and a key to take effect. The player scans the
# keyboard once a frame; the injection holds a tapped key for longer than that.
START_TIMEOUT_SECONDS = 8.0
KEY_TIMEOUT_SECONDS = 2.0
POLL_SECONDS = 0.05
# How long the suite watches for something that must not happen, and the window in which it
# counts the play calls.
QUIET_SECONDS = 1.0
CALL_WINDOW_SECONDS = 1.0
# Fast forward calls play from a loop instead of once a frame; with this play routine that is
# hundreds of times more often, so a factor of 4 leaves a wide margin.
FAST_FORWARD_FACTOR = 4


class Player:
    """The tune on the device, and the keys of the computer it plays on."""

    def __init__(self, args) -> None:
        target = targets.parse(args.host)
        self.device = UltimateApi(target.device, args.password or None, args.timeout)
        self.keys = UltimateApi(target.input_host, args.password or None, args.timeout)

    def start(self) -> None:
        tune = psid(2, assemble(PROGRAM)[2:], load=LOAD_ADDRESS, title="SID PLAYER KEYS",
                    songs=SONGS)
        code, _, response = self.device.runners.upload("sidplay", tune)
        if code != 200:
            raise Failure(f"the device refused the tune with HTTP {code}: {refusal(response)}")
        self.wait_for(lambda: self.calls() > 0, START_TIMEOUT_SECONDS, "play to be called")

    def read(self, address: int, size: int = 1) -> int:
        return int.from_bytes(self.device.machine.readmem(address, size), "little")

    def calls(self) -> int:
        return self.read(CALLS_ADDRESS, 2)

    def song(self) -> int:
        """The song init was called with last, counted from 1."""
        return self.read(SONG_ADDRESS) + 1

    def inits(self) -> int:
        return self.read(INITS_ADDRESS)

    def tap(self, key: str) -> None:
        self.keys.machine.press(key)

    def wait_for(self, done, timeout: float, what: str) -> None:
        deadline = time.monotonic() + timeout
        while not done():
            if time.monotonic() >= deadline:
                raise Failure(f"waited {timeout:.0f}s for {what}")
            time.sleep(POLL_SECONDS)

    def calls_in_a_window(self) -> int:
        start = self.calls()
        time.sleep(CALL_WINDOW_SECONDS)
        return (self.calls() - start) & 0xFFFF

    def song_line(self) -> str:
        text = screen_text(self.device.machine.readmem(screen_address(self.device), SCREEN_BYTES))
        rows = [text[r:r + 40] for r in range(0, len(text), 40)]
        return next((row.strip() for row in rows if row.startswith("SONG")), "")

    def select(self, key: str, song: int) -> None:
        """Taps `key` and checks that the player starts `song` and shows it."""
        inits = self.inits()
        self.tap(key)
        self.wait_for(lambda: self.inits() != inits, KEY_TIMEOUT_SECONDS,
                      f"the {key!r} key to start song {song}")
        if self.song() != song:
            raise Failure(f"the {key!r} key started song {self.song()}, not {song}")
        shown = f"{song} / {SONGS}"
        self.wait_for(lambda: shown in self.song_line(), KEY_TIMEOUT_SECONDS,
                      f"the SONG line to show {shown}; it shows {self.song_line()!r}")
        detail(f"{key!r}: song {song}, {self.song_line()!r}")

    def expect_no_new_song(self, key: str) -> None:
        inits = self.inits()
        self.tap(key)
        time.sleep(QUIET_SECONDS)
        if self.inits() != inits:
            raise Failure(f"the {key!r} key started song {self.song()}")

    def expect_playing(self, what: str) -> int:
        per_window = self.calls_in_a_window()
        if per_window < MIN_CALLS_PER_WINDOW:
            raise Failure(f"{what}: play was called {per_window} times in a second, "
                          f"under {MIN_CALLS_PER_WINDOW}")
        return per_window

    def moving(self) -> bool:
        """Whether play is called within a few frames."""
        first = self.calls()
        time.sleep(0.1)
        return self.calls() != first

    def pause(self) -> None:
        self.tap("space")
        self.wait_for(lambda: not self.moving(), KEY_TIMEOUT_SECONDS,
                      "the space key to pause the tune")
        per_window = self.calls_in_a_window()
        if per_window:
            raise Failure(f"paused, play was still called {per_window} times in a second")

    def resume(self) -> None:
        self.tap("space")
        self.wait_for(self.moving, KEY_TIMEOUT_SECONDS, "the space key to resume the tune")
        self.expect_playing("resumed")


def check_number_key(player: Player) -> None:
    player.start()
    if player.song() != 1:
        raise Failure(f"the tune started with song {player.song()}, not its start song 1")
    player.select("2", 2)
    player.expect_playing("song 2")


def check_plus_and_minus(player: Player) -> None:
    player.start()
    player.select("plus", 2)
    player.select("minus", 1)
    player.select("minus", 3)    # wraps to the last song
    player.select("plus", 1)     # and back to the first


def check_number_beyond_the_last_song(player: Player) -> None:
    player.start()
    player.expect_no_new_song("4")


def check_space_pauses_and_resumes(player: Player) -> None:
    player.start()
    player.pause()
    player.resume()


def check_song_keys_wait_for_resume(player: Player) -> None:
    player.start()
    player.pause()
    player.expect_no_new_song("2")
    player.expect_no_new_song("plus")
    player.resume()
    player.select("2", 2)


def check_fast_forward(player: Player) -> None:
    player.start()
    normal = player.expect_playing("before <-")
    player.keys.machine.send_input([{"kind": "keyboard", "inputs": ["arrow_left"],
                                     "transition": "press"}])
    try:
        fast = player.calls_in_a_window()
    finally:
        player.keys.machine.send_input([{"kind": "keyboard", "inputs": ["arrow_left"],
                                         "transition": "release"}])
    detail(f"play called {normal} times a second, {fast} while <- is held")
    if fast < FAST_FORWARD_FACTOR * normal:
        raise Failure(f"holding <- called play {fast} times in a second, "
                      f"not {FAST_FORWARD_FACTOR} times the {normal} of normal play")
    after = player.calls_in_a_window()
    if after >= FAST_FORWARD_FACTOR * normal:
        raise Failure(f"after <- was released, play was still called {after} times a second")


def run(args) -> None:
    player = Player(args)
    checks = (
        ("a number key selects that song and the screen shows it", check_number_key),
        ("+ and - step through the songs and wrap around", check_plus_and_minus),
        ("a number beyond the last song does nothing", check_number_beyond_the_last_song),
        ("space pauses the tune and resumes it", check_space_pauses_and_resumes),
        ("the song keys do nothing while the tune is paused", check_song_keys_wait_for_resume),
        ("holding <- fast forwards the tune", check_fast_forward),
    )
    # Every check runs, so one failure does not hide the result of the others.
    failures = []
    try:
        for label, fn in checks:
            try:
                with check(label):
                    fn(player)
            except Failure as exc:
                failures.append(exc)
        if failures:
            raise failures[0]
    finally:
        teardown_step("release the keys", player.keys.machine.release_all)
        # A reboot removes the player's cartridge and ends the SID configuration of the
        # tune; see sid_top_of_memory_test.py.
        teardown_step("stop the tune", player.device.machine.reboot)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Check the keys of the SID player: song selection, pause and fast forward.")
    cli.add_device_arguments(parser)
    args = parser.parse_args()
    try:
        run(args)
    except Exception as exc:            # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
