#!/usr/bin/env python3
"""Soak: a random walk over the stream steps, checked against the model after every step.

Starts, stops, retargets and option changes of the four streams, picture and video
standard changes, screenshot bursts, abandoned screenshots, pause and reset, drawn
from a seed that is printed. A failure names the seed and every step; the same seed
takes the same steps.

    ./stream_walk_soak_test.py -H u64 --duration 30m
    ./stream_walk_soak_test.py -H u64 --seed 1234 --steps 200
"""

import random
import argparse
import sys
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
import wifi_stream as ws  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_walk_soak_test"
BUDGETS = {"standard": 1800.0, "deep": 3600.0}
DEFAULT_SECONDS = {"smoke": 120.0, "soak": 1800.0, "stress": 1800.0}
OPTIONS = {(sb.VIDEO, sb.WIFI): [{}, {"palette": 1}, {"frame_interval": 2}, {"frame_interval": 3, "palette": 1}],
           (sb.AUDIO, sb.WIFI): [options for _, options in ws.sound_options()],
           (sb.VIDEO, sb.ETHERNET): [{}, {"palette": 1}], (sb.AUDIO, sb.ETHERNET): [{}]}
# (step, weight)
STEPS = (("toggle", 10), ("restart", 4), ("retarget", 2), ("stop all", 1), ("picture", 3), ("standard", 1),
         ("screenshots", 2), ("abandon", 1), ("pause", 1), ("reset", 1))


def one_step(rig: sb.Rig, rng: random.Random) -> str:
    kind = rng.choices([name for name, _ in STEPS], [weight for _, weight in STEPS])[0]
    key = rng.choice(rig.keys)
    options = rng.choice(OPTIONS[key])
    spare = rng.random() < 0.5
    mark = rig.mark()
    touched: tuple = ()
    text = kind
    running = key in rig.model
    if kind == "toggle" and running:
        rig.stop(*key)
        text = f"stop {sb.NAMES[key]}"
    elif kind in ("toggle", "restart", "retarget"):
        sink = rig.sink(("second", key), key[1]) if kind == "retarget" or spare else rig.sink(key)
        rig.start(*key, sink=sink, **options)
        touched = (key,)
        text = f"start {sb.NAMES[key]} {options} to {sink.address}"
    elif kind == "stop all":
        rig.stop_all()
    elif kind == "picture":
        rig.change_picture()
    elif kind == "standard":
        rig.set_standard("NTSC" if rig.standard == "PAL" else "PAL")
    elif kind == "screenshots" and rig.shots:
        for n in range(8):
            code, body = rig.bench.screenshot(n % 2 == 0)
            sb.expect(code == 200, f"screenshot answered HTTP {code}: {body[:120]!r}")
            lines, indices = sb.screenshot_picture(body, n % 2 == 0)
            sb.expect(sb.shift_of(indices, lines) == rig.shift, "an old or wrong picture")
    elif kind == "abandon" and rig.shots:
        how = rng.choice(("abort", "half"))
        rig.bench.broken_screenshot(how)
        text = f"abandon a screenshot: {how}"
    elif kind == "pause":
        rig.bench.machine("pause")
        rig.bench.machine("resume")
    elif kind == "reset":
        rig.bench.reset()
        rig.bench.fixture()
        rig.shift = 0
    text = f"{text} ({rig.standard})"
    rig.history.append(text)
    rig.check(mark, touched=touched, shot=kind != "pause")
    return text


def walk(rig: sb.Rig, level: sb.Level) -> None:
    seed = rig.args.seed if rig.args.seed is not None else random.SystemRandom().randrange(1 << 32)
    rng = random.Random(seed)
    detail(f"seed {seed}")
    seconds = rig.args.duration or (None if rig.args.steps else DEFAULT_SECONDS[rig.args.profile])
    end = rig.bench.now() + seconds if seconds else None
    rig.history = []
    original = rig.standard
    heap = rig.bench.heap()
    try:
        while (end is None or rig.bench.now() < end) and (not rig.args.steps or len(rig.history) < rig.args.steps):
            one_step(rig, rng)
        rig.healthy()
        rig.heap_back(heap, "after the walk")
    except Exception as exc:
        steps = "\n".join(f"  {n + 1}. {step}" for n, step in enumerate(rig.history))
        raise sb.Failure(f"seed {seed}, step {len(rig.history)}: {exc}\nsteps:\n{steps}") from exc
    finally:
        rig.set_standard(original)
    detail(f"{len(rig.history)} steps with seed {seed}")


def arguments(parser) -> None:
    parser.add_argument("--profile", choices=tuple(DEFAULT_SECONDS), default="soak")
    parser.add_argument("--seed", type=int, default=None, help="repeat the steps of an earlier run")
    parser.add_argument("--duration", type=cli.parse_duration, default=None, help="e.g. 45s, 30m, 2h")
    parser.add_argument("--steps", type=int, default=None, help="stop after this many steps")


CASES = (("a random walk over the stream steps", walk, set()),)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
