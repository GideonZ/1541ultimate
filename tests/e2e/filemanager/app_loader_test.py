#!/usr/bin/env python3
"""E2E: run an app from the file browser and return to a working menu.

The app is software/appsdk/samples/hello, built before the test:

    make -C software/appsdk/samples/hello

The test uploads it to /Temp, starts it with "Run App", reads its dialog, and
checks that the browser works afterwards. It also starts a damaged copy, which
the firmware has to refuse with a message.

"Run App" also registers the app. The test starts it from the task menu, then
deletes the file and checks that the entry reports this and goes away. The
registry itself is covered by software/app_loader/tests, including its reload.
"""

import argparse
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import ftp as ftp_lib
import targets
from api import UltimateApi
from report import (Failure, check, format_exception, section, suite_fail, suite_ok,
                    teardown_step)
from ui_backend import add_mode_argument, make_browser

SUITE = "app_loader_test"
APP_FILE = Path(__file__).resolve().parents[3] / "software/appsdk/samples/hello/hello.u2a"
DIRECTORY = "/Temp"
GOOD = "e2ehello.u2a"
DAMAGED = "e2ebroken.u2a"
RUNS = 3
CATEGORY = "Apps"


def answer(browser, text: str, key: str) -> None:
    """Wait for a dialog and press one of its buttons."""
    browser.wait_for_text(text)
    browser.press_popup_button(key)
    browser.wait_until_gone(text)


def run_app(browser, name: str, expected: str, offers_copy: bool = True) -> None:
    """Start an app, decline the copy to the flash and answer its dialog with OK."""
    browser.go_to_directory(DIRECTORY)
    browser.select_entry(name)
    browser.invoke_context_action("Run App")
    if offers_copy:
        answer(browser, "to the internal flash?", "n")
    answer(browser, expected, "o")


def start_from_task_menu(browser) -> None:
    """Pick the category of the app. It has one entry, so the menu starts that without a submenu."""
    browser.go_to_root()
    browser.choose_overlay_item(browser.open_task_menu(), CATEGORY)


def check_browser(browser) -> None:
    """The file browser is back and still opens the context menu of a file."""
    browser.go_to_directory(DIRECTORY)
    browser.select_entry(GOOD)
    if "Run App" not in browser.open_context_menu():
        raise Failure(f"no context menu after the app; screen was:\n{browser.screen()}")
    browser.go_to_root()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    add_mode_argument(parser)
    args = parser.parse_args()

    if not APP_FILE.exists():
        suite_fail(SUITE, f"{APP_FILE} is missing; run make -C {APP_FILE.parent}")
        return 1
    app = APP_FILE.read_bytes()

    api = UltimateApi(args.host, args.password, timeout=args.timeout)
    browser = None
    try:
        with ftp_lib.session(targets.device_of(args.host), args.password) as client:
            ftp_lib.store(client, f"{DIRECTORY}/{GOOD}", app)
            ftp_lib.store(client, f"{DIRECTORY}/{DAMAGED}", app[:-1])
        api.machine.pause()  # an app only starts while the C64 is stopped
        browser = make_browser(args.mode, args.host, args.password or None, args.timeout)

        section("Run App")
        for run in range(1, RUNS + 1):
            with check(f"hello runs and returns ({run} of {RUNS})"):
                run_app(browser, GOOD, "Hello World")
                check_browser(browser)
        with check("a damaged file is refused"):
            run_app(browser, DAMAGED, "The app file is damaged.", offers_copy=False)
            check_browser(browser)

        section("Task menu")
        with check("the registered app runs from the task menu"):
            start_from_task_menu(browser)
            answer(browser, "Hello World", "o")
            check_browser(browser)
        with check("the entry goes away with the file"):
            with ftp_lib.session(targets.device_of(args.host), args.password) as client:
                ftp_lib.delete_quietly(client, f"{DIRECTORY}/{GOOD}")
            start_from_task_menu(browser)
            answer(browser, "App not found, entry removed.", "o")
            if CATEGORY in browser.open_task_menu():
                raise Failure(f"{CATEGORY!r} is still in the task menu")
            browser.press("ESC")
    except Exception as exc:  # noqa: BLE001
        suite_fail(SUITE, format_exception(exc))
        return 1
    finally:
        if browser:
            teardown_step("close the menu", browser.close)
        teardown_step("resume the C64", api.machine.resume)
        with ftp_lib.session(targets.device_of(args.host), args.password) as client:
            for name in (GOOD, DAMAGED):
                ftp_lib.delete_quietly(client, f"{DIRECTORY}/{name}")
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
