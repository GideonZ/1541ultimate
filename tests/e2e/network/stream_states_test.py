#!/usr/bin/env python3
"""E2E: every state of the four streams and every step between two states.

Wi-Fi video, Wi-Fi sound, Ethernet video and Ethernet sound are on or off: 16 states
and 64 single starts and stops. At the deep profile one closed route takes every step
once; below it a short route passes through every state and switches each stream while
each other one is on and while it is off. After every step the list, the packets of the running streams, the silence
of the others, a screenshot and Wi-Fi against Ethernet are checked.

    ./run-tests --suite stream-states u64
"""

import argparse
import sys
from collections import deque
from itertools import pairwise, permutations
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
import wifi_stream as ws  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "stream_states_test"
BUDGETS = {"standard": 24.0, "deep": 65.0}
SOUND = [options for _, options in ws.sound_options()]


def full_route(bits: int) -> list[tuple[int, int]]:
    """(stream, state after) of an Eulerian circuit of the directed cube, from all off, always the same."""
    unused = {state: [state ^ 1 << bit for bit in reversed(range(bits))] for state in range(1 << bits)}
    stack, circuit = [0], []
    while stack:
        if unused[stack[-1]]:
            stack.append(unused[stack[-1]].pop())
        else:
            circuit.append(stack.pop())
    circuit.reverse()
    return [((a ^ b).bit_length() - 1, b) for a, b in pairwise(circuit)]


def covered(state: int, bit: int, bits: int) -> set:
    return {(bit, other, state >> other & 1) for other in range(bits) if other != bit}


def pair_route(bits: int) -> list[tuple[int, int]]:
    """A short closed route through every state: each stream is also switched while each other one is on
    and while it is off."""
    wanted = {(s, t, v) for s, t in permutations(range(bits), 2) for v in (0, 1)}
    unseen = set(range(1, 1 << bits))
    state, route = 0, []

    def gain(at: int, bit: int) -> int:
        return len(covered(at, bit, bits) & wanted) + 2 * (at ^ 1 << bit in unseen)

    def take(bit: int) -> None:
        nonlocal state
        wanted.difference_update(covered(state, bit, bits))
        state ^= 1 << bit
        unseen.discard(state)
        route.append((bit, state))

    def path_to(goal) -> list[int]:
        queue, seen = deque([(state, [])]), {state}
        while queue:
            at, path = queue.popleft()
            if goal(at):
                return path
            for bit in range(bits):
                if at ^ 1 << bit not in seen:
                    seen.add(at ^ 1 << bit)
                    queue.append((at ^ 1 << bit, [*path, bit]))
        return []

    while wanted or unseen:
        gains = [gain(state, bit) for bit in range(bits)]
        if max(gains):
            take(gains.index(max(gains)))
        else:
            for bit in path_to(lambda at: any(gain(at, b) for b in range(bits))):
                take(bit)
    for bit in path_to(lambda at: at == 0):
        take(bit)
    return route


def walk_states(rig: sb.Rig, level: sb.Level) -> None:
    keys = rig.keys
    route = (full_route if level.deep else pair_route)(len(keys))
    sounds = iter(SOUND * 8)
    rig.stop_all()
    for index, (bit, state) in enumerate(route):
        stream, interface = key = keys[bit]
        mark = rig.mark()
        try:
            if state >> bit & 1:
                options = next(sounds) if key == (sb.AUDIO, sb.WIFI) else {}
                rig.start(stream, interface, **options)
                rig.check(mark, touched=(key,))
            else:
                rig.stop(stream, interface)
                rig.check(mark)
        except sb.Failure as exc:
            raise sb.Failure(f"step {index + 1}: {'start' if key in rig.model else 'stop'} "
                             f"{sb.NAMES[key]}, running {[sb.NAMES[k] for k in rig.model]}: {exc}") from None
    detail(f"{len(route)} steps")


def steps_without_a_change(rig: sb.Rig, level: sb.Level) -> None:
    """Every stream on, then starts and stops that leave the set of running streams as it is."""
    mark = rig.mark()
    for stream, interface in rig.keys:
        rig.start(stream, interface)
    rig.check(mark, touched=rig.keys)
    others = {(sb.AUDIO, sb.WIFI): SOUND if level.deep else SOUND[1:],
              (sb.VIDEO, sb.WIFI): [{"frame_interval": 2}, {"palette": 1}],
              (sb.VIDEO, sb.ETHERNET): [{"palette": 1}], (sb.AUDIO, sb.ETHERNET): [{}]}
    for key in rig.keys if level.deep else rig.keys[:2]:     # the Wi-Fi streams
        second = rig.sink(("second", key), key[1])
        steps = [("again with the same options", None, {}),
                 *[("with other options", None, o) for o in others[key]],
                 ("to another port", second, {})]
        for what, sink, options in steps:
            mark = rig.mark()
            rig.start(*key, sink=sink, **options)
            try:
                rig.check(mark, touched=(key,), shot=level.deep)
            except sb.Failure as exc:
                raise sb.Failure(f"start {sb.NAMES[key]} {what} {options}: {exc}") from None
        mark = rig.mark()
        rig.stop(*key)
        rig.check(mark, shot=level.deep)
        rig.stop(*key)
        rig.check(mark, shot=False)
    mark = rig.mark()
    rig.stop_all()
    rig.stop_all()
    rig.check(mark)


CASES = (
    ("every step between the states of the streams", walk_states, set()),
    ("start again, retarget, stop what is off, stop all twice", steps_without_a_change, set()),
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
