#!/usr/bin/env python3
"""The stream state, screenshot, race, option, menu and live change suites against a simulated device.

Each suite has to pass on the sound stand-in of `tests/e2e/lib/sim_device.py` and
fail on it with a planted defect. The level that finds a defect is printed; a
defect that only the deep level finds is listed with the reason. --deep adds the
deep runs and lists what deep and stream-core find. Needs no device.

    ./run-tests --suite stream-model
"""

import argparse
import contextlib
import importlib
import importlib.util
import io
import os
import sys
import time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path
from types import SimpleNamespace

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402

for _directory in (bootstrap.directory("e2e", "av"), bootstrap.directory("e2e", "network"),
                   bootstrap.directory("soak", "network")):
    sys.path.insert(0, _directory)

import sim_device  # noqa: E402
import stream_bench as sb  # noqa: E402
from report import check, detail, format_exception, suite_fail, suite_ok  # noqa: E402

SUITE = "e2e_streams_sim_test"
MODULES = {"core": "stream_core_test", "states": "stream_states_test", "hammer": "screenshot_hammer_test",
           "races": "stream_races_test", "options": "stream_start_options_test", "menu": "stream_menu_rest_test",
           "changes": "stream_live_changes_test", "walk": "stream_walk_soak_test"}
# (defect of SimBench, suite that has to find it, what it does wrong)
DEFECTS = [
    ("stop_ends_other", "states", "stopping one Wi-Fi stream ends the other"),
    ("start_restarts_other", "states", "a start begins the other Wi-Fi stream again"),
    ("list_extra", "states", "the list has an entry for a stream that does not run"),
    ("stop_is_ignored", "states", "a stream goes on after its stop"),
    ("restart_keeps_numbers", "states", "a start on a running stream keeps the old stream"),
    ("retarget_ignored", "states", "a start with another destination keeps the old one"),
    ("new_options_ignored", "states", "a start with other options keeps the old ones"),
    ("sound_loss", "states", "Wi-Fi sound loses one block in sixteen"),
    ("wrong_sample", "states", "one Wi-Fi sample differs from the Ethernet sample"),
    ("wrong_pixel", "states", "the Wi-Fi picture differs from the Ethernet picture"),
    ("old_screenshot", "hammer", "a screenshot shows the picture before the last change"),
    ("torn_screenshot", "hammer", "a screenshot holds two pictures"),
    ("shot_leaks", "hammer", "every screenshot keeps 4 KB"),
    ("shot_503", "hammer", "one screenshot in five is refused, with one client too"),
    ("shot_500_under_load", "hammer", "a screenshot fails with 500 while two streams run"),
    ("shot_freezes_stream", "hammer", "a screenshot holds the streams up for half a second"),
    ("shot_starts_stream", "states", "a screenshot starts the Wi-Fi video stream"),
    ("ring_leaks", "hammer", "a stop of the Wi-Fi video does not free its ring"),
    ("broken_client_leaks", "races", "an abandoned screenshot keeps its buffer"),
    ("broken_client_wedges", "races", "a client that reads half an answer ends the screenshots"),
    ("limit_ignored", "races", "a stream outlives its time limit"),
    ("limit_ends_wifi", "races", "a time limit ends the Wi-Fi stream too"),
    ("limit_inherited", "races", "a start without a time limit keeps the limit of the start before"),
    ("failed_start_ends_debug", "races", "a video start that fails ends the debug stream"),
    ("debug_beside_video", "races", "video and debug run together over Ethernet"),
    ("port_unchecked", "options", "a port that is no number from 1 to 65535 is accepted"),
    ("empty_ip_starts", "options", "an Ethernet start with an empty address goes to the saved destination"),
    ("reset_stops_stream", "races", "a reset of the C64 ends the Wi-Fi video stream"),
    ("interval_ignored", "options", "frame_interval has no effect"),
    ("palette_never", "options", "palette=1 sends no palette packets"),
    ("palette_always", "options", "palette packets without palette=1"),
    ("default_rate_24", "options", "sound without sample_rate comes at 24000 Hz"),
    ("option_changes_other", "options", "channel_mode=mono ends the frame_interval of the video stream"),
    ("list_old_options", "options", "the list keeps the old channel_mode"),
    ("invalid_accepted", "options", "a wrong frame_interval is accepted"),
    ("invalid_stops_stream", "options", "a refused start ends the running stream"),
    ("wrong_error_text", "options", "another error text"),
    ("unknown_option_accepted", "options", "an unknown parameter is accepted"),
    ("menu_shows_no_stop", "menu", "the menu offers a start for a stream that REST started"),
    ("menu_stop_ends_other_interface", "menu", "a stop in the menu ends the stream of the other interface"),
    ("menu_ignores_settings", "menu", "a start in the menu takes no sound setting"),
    ("rest_uses_settings", "menu", "a REST start without options takes the menu setting"),
    ("rest_saves_destination", "menu", "a REST start changes the saved destination"),
    ("cancel_starts", "menu", "a cancelled Send to starts the stream"),
    ("dma_stops_wifi", "menu", "the DMA service ends the Wi-Fi stream"),
    ("standard_loses_options", "changes", "the restart for a new standard loses the options"),
    ("lines_stay_272", "changes", "272 lines go on being sent after a change to NTSC"),
    ("auto_stays_mono", "changes", "auto sound stays mono after panning"),
    ("standard_stops_stream", "changes", "a change of standard ends the Wi-Fi video for good"),
    ("rate_stays", "changes", "half rate sound comes back at the full rate after a change of standard"),
    ("standard_restarts_ethernet", "changes", "a change of standard restarts the Ethernet streams too"),
    ("mixer_change_gap", "changes", "a mixer change loses 40 packets of sound"),
    ("palette_not_on_ethernet", "changes", "a palette change does not reach the Ethernet receiver"),
    ("stop_ends_other", "core", "stopping one Wi-Fi stream ends the other"),
    ("old_screenshot", "core", "a screenshot shows the picture before the last change"),
]
# Defects that only the deep level finds, with the reason.
DEEP_ONLY: dict[str, str] = {}


def run_suite(suite: str, level: str, defect: str = "") -> tuple[str, float, str]:
    """(failure message or "", seconds of device time on the stand-in, output)."""
    module = importlib.import_module(MODULES[suite])
    bench = sim_device.SimBench(defects={defect} if defect else set())
    rig = sb.Rig(bench)
    rig.args = SimpleNamespace(seed=4, steps=25, duration=None, profile="soak", summary=os.devnull)
    out = io.StringIO()
    failure = ""
    began = bench.now()
    with contextlib.redirect_stdout(out):
        try:
            with bench.saved_settings() if suite in ("menu", "core") else contextlib.nullcontext():
                rig.setup()
                sb.run_cases(rig, module.CASES, sb.Level(level))
                rig.stop_all()
        except Exception as exc:  # noqa: BLE001 - a planted defect may fail in any way
            failure = format_exception(exc)
    return failure, bench.now() - began, out.getvalue()


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--deep", action="store_true", help="also the deep level, and what deep and quick find (minutes)")
    deep = parser.parse_args().deep
    started = time.monotonic()
    found = [s for s in MODULES if importlib.util.find_spec(MODULES[s])]
    try:
        with ProcessPoolExecutor(max_workers=min(2, os.cpu_count() or 1)) as pool:
            with check("every suite passes on the sound stand-in"):
                levels = [(s, level) for s in found for level in ("standard", "deep")
                          if level == "standard" or (deep and s not in ("core", "walk"))]
                for (suite, level), (failure, seconds, _) in zip(
                        levels, pool.map(run_suite, *zip(*levels, strict=True)), strict=True):
                    sb.expect(not failure, f"{suite} at {level}: {failure}")
                    detail(f"{suite} {level}: {seconds:.0f}s on the stand-in's clock")
            with check("every planted defect is found"):
                defects = [d for d in DEFECTS if d[1] in found]
                jobs = [(suite, "standard", name) for name, suite, _ in defects]
                missed = []
                for (name, suite, what), (failure, _, _) in zip(defects, pool.map(run_suite, *zip(*jobs, strict=True)),
                                                                strict=True):
                    level = "standard"
                    if not failure:
                        level, failure = "deep", run_suite(suite, "deep", name)[0]
                        sb.expect(not failure or name in DEEP_ONLY, f"{name}: only the deep level finds it")
                    if failure:
                        detail(f"{name} ({what}): {suite} at {level}: {' '.join(failure.split())[:90]}")
                    else:
                        missed.append(name)
                sb.expect(not missed, f"not found: {missed}")
                names = {d[0] for d in defects}
                detail(f"{len(names)} planted defects in {len(defects)} runs")
            if deep:
                with check("what the deep level and the quick core suite find"):
                    for label, suites, level in (("deep", [d[1] for d in defects], "deep"),
                                                 ("quick (stream-core)", ["core"] * len(defects), "standard")):
                        jobs = [(suite, level, d[0]) for suite, d in zip(suites, defects, strict=True)]
                        results = pool.map(run_suite, *zip(*jobs, strict=True))
                        got = {d[0] for d, (failure, _, _) in zip(defects, results, strict=True) if failure}
                        detail(f"{label} finds {len(got)} of {len(names)}, not: {', '.join(sorted(names - got)) or 'none'}")
    except Exception as exc:  # noqa: BLE001 - reported as the suite's failure
        suite_fail(SUITE, format_exception(exc))
        return 1
    detail(f"duration {time.monotonic() - started:.0f}s")
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
