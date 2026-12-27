#!/usr/bin/env python3
"""E2E: screenshots without a pause, under every stream load.

For each load (no stream, Wi-Fi sound, Wi-Fi video, both Wi-Fi streams, both
Ethernet streams, all four) several clients take raw and PNG screenshots while the
picture changes. Every answer is a correct picture or a documented 503, a
screenshot asked for after a change shows the new picture, no picture of
alternating colours is torn, the streams go on, REST answers, and the heap comes
back. A file transfer holds neither a screenshot nor REST up. The figures go into a JSON file (--summary). The standard profile runs three
loads with 1 and 4 clients, the deep one all six with 1, 4 and 12.

    ./run-tests --suite screenshot-hammer u64
"""

import argparse
import json
import statistics
import sys
import tempfile
from itertools import pairwise
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401

import screenshot_decode as shot  # noqa: E402
import cli  # noqa: E402
import stream_bench as sb  # noqa: E402
import wifi_load as wl  # noqa: E402
import wifi_stream as ws  # noqa: E402
from report import detail, suite_fail, suite_ok, suite_skip  # noqa: E402

SUITE = "screenshot_hammer_test"
BUDGETS = {"standard": 28.0, "deep": 280.0}
LOADS = {"no stream": (), "Wi-Fi sound": ((sb.AUDIO, sb.WIFI),), "Wi-Fi video": ((sb.VIDEO, sb.WIFI),),
         "both Wi-Fi streams": ((sb.VIDEO, sb.WIFI), (sb.AUDIO, sb.WIFI)),
         "both Ethernet streams": ((sb.VIDEO, sb.ETHERNET), (sb.AUDIO, sb.ETHERNET)), "all four streams": sb.FOUR}
STANDARD_LOADS = ("Wi-Fi sound", "both Wi-Fi streams", "all four streams")
MIN_FPS = 5.0 * 0.9             # 90% of the Wi-Fi video floor
MAX_FRAME_GAP_S = 1.0           # as screenshot_test.py
MAX_SOUND_GAP_S = 0.25          # as screenshot_test.py
REST_DURING_S = 5.0             # half the budget for a REST reply and picture change under load
REST_AFTER_S = 1.0              # budget for a REST reply once the screenshot load ends
# The HTTP server takes its 4 connections one request at a time (httpd.cc) and a screenshot waits for its
# lock, so more clients are no reason for a 503; only a grab that fails is. Up to 4 clients, on two devices: 0 of 66.
MAX_503_SHARE = 0.05
BESIDE_TRANSFER_S = 2.0         # a screenshot, and a REST call, while files are transferred: 0.34 s measured
TRANSFER_SECONDS = 2.5          # several uploads and downloads of 512 KB
STALE_CHECKS = 200              # at least, in a deep run


def shoot(rig: sb.Rig, clients: int, each: int, meanwhile=None) -> list[tuple]:
    """(sent, seconds, raw, HTTP code, body) of every request; `meanwhile` runs at half time."""
    results: list[tuple] = []

    def client(index: int):
        def run() -> None:
            for n in range(each):
                raw = (index + n) % 2 == 0
                sent = rig.bench.now()
                code, body = rig.bench.screenshot(raw, timeout=ws.SCREENSHOT_TIMEOUT_SECONDS)
                results.append((sent, rig.bench.now() - sent, raw, code, body))
        return run

    def half() -> None:
        rig.bench.wait(lambda: len(results) >= clients * each // 2, ws.SCREENSHOT_TIMEOUT_SECONDS * each,
                       "half of the screenshots")
        meanwhile()

    sb.parallel([client(i) for i in range(clients)] + ([half] if meanwhile else []),
                timeout=ws.SCREENSHOT_TIMEOUT_SECONDS * each)
    return results


def picture_of(rig: sb.Rig, raw: bool, body: bytes) -> bytes:
    lines, indices = sb.screenshot_picture(body, raw)
    sb.expect(lines == rig.lines, f"a screenshot of {lines} lines in {rig.standard}")
    return indices


def refused(clients: int, code: int, body: bytes) -> bool:
    """Whether the answer is a documented 503; anything else than that and 200 fails."""
    if code == 200:
        return False
    sb.expect(code == 503 and any(text.encode() in body for text in sb.SHOT_503),
              f"screenshot answered HTTP {code}: {body[:120]!r}")
    sb.expect(clients > 1, f"503 with one client: {body[:120]!r}")
    return True


def bars_round(rig: sb.Rig, clients: int, each: int, totals: dict) -> list[tuple]:
    """Change the picture, then shoot while it changes once more."""
    rig.change_picture()
    before, after = rig.shift, (rig.shift + 1) % sb.SHIFTS
    changed: list[float] = []

    def change() -> None:
        rig.bench.version_answers()
        changed.append(rig.bench.now())
        rig.change_picture()
        changed.append(rig.bench.now())

    results = shoot(rig, clients, each, change)
    busy = sum(code == 503 for _, _, _, code, _ in results)
    sb.expect(busy <= max(1, int(MAX_503_SHARE * len(results))),
              f"{busy} of {len(results)} screenshots answered 503 with {clients} clients")
    start, end = changed
    sb.expect(end - start <= 2 * REST_DURING_S, f"REST took {end - start:.1f}s during the load")
    for sent, seconds, raw, code, body in results:
        totals["shots"] += 1
        if refused(clients, code, body):
            totals["503"] += 1
            continue
        indices = picture_of(rig, raw, body)
        if sent > end:
            sb.expect(sb.shift_of(indices, rig.lines) == after,
                      "an old picture: a screenshot asked for after the change shows the one before it")
            totals["stale checks"] += 1
        elif sent + seconds < start:
            sb.expect(sb.shift_of(indices, rig.lines) == before, "an old picture before the change")
            totals["stale checks"] += 1
        else:       # grabbed while the colours were written: each cell is the old or the new colour
            sb.expect(sb.row_shifts(indices, rig.lines) <= {before, after},
                      "a torn or wrong picture while the colours changed")
    return results


def flip_round(rig: sb.Rig, clients: int, each: int, totals: dict) -> None:
    rig.bench.write(ws.MODE_ADDRESS, bytes([ws.MODE_FLIP]))
    try:
        rig.bench.sleep(0.05)       # a frame of the new mode has been drawn
        for _, _, raw, code, body in shoot(rig, clients, each):
            totals["shots"] += 1
            if refused(clients, code, body):
                totals["503"] += 1
            else:
                ws.flip_colour(picture_of(rig, raw, body))
    finally:
        rig.bench.write(ws.MODE_ADDRESS, bytes([ws.MODE_BARS]))
        rig.bench.sleep(0.05)


def stream_rates(rig: sb.Rig, start: float, end: float, limit) -> dict[str, float]:
    """The picture rate of each video stream between two moments; raise when a stream stood still."""
    rates = {}
    for running in rig.model.values():
        times = [t for t, d in rig.sink_of(running).since(start)
                 if t <= end and not sb.sr.is_palette_datagram(d) and (running.stream != sb.VIDEO or d[5] >> 7)]
        longest = MAX_FRAME_GAP_S if running.stream == sb.VIDEO else MAX_SOUND_GAP_S
        name = sb.NAMES[running.key]
        gap = max((b - a for a, b in pairwise([start, *times, end])), default=end - start)
        limit(gap <= longest, f"{name} stood still for {gap:.2f}s")
        if running.stream == sb.VIDEO and end - start >= 1.0:
            rates[name] = len(times) / (end - start)
            limit(rates[name] >= MIN_FPS, f"{name}: {rates[name]:.1f} pictures a second during the load")
    return rates


def load(rig: sb.Rig, keys: tuple, clients: tuple, each: int, flip: bool, totals: dict) -> list[dict]:
    before_heap = rig.bench.heap()
    mark = rig.mark()
    for key in keys:
        rig.start(*key)
    rig.check(mark, touched=keys, shot=False)
    baseline: dict[str, float] = {}
    if keys and not totals["rates before"] and any(stream == sb.VIDEO for stream, _ in keys):
        def without_load(limit) -> None:
            mark = rig.mark()
            rig.bench.sleep(1.0)        # the picture rate without a load, once a run
            baseline.update(stream_rates(rig, mark, rig.bench.now(), limit))

        ws.repeat_once(without_load)
        totals["rates before"] = len(baseline)
    figures = []
    for count in clients:
        row: dict = {}

        def round_of(limit, count=count, row=row) -> None:
            start = rig.bench.now()
            # One client takes twice as many, so that an answer that is refused now and then is seen.
            results = bars_round(rig, count, each * 2 if count == 1 else each, totals)
            end = rig.bench.now()
            times = [seconds for _, seconds, *_ in results]
            row.update({"clients": count, "requests": len(results), "per_second": round(len(results) / (end - start), 2),
                        "median_s": round(statistics.median(times), 3), "p99_s": round(wl.percentile(times, 0.99), 3),
                        "fps_before": baseline, "fps_during": stream_rates(rig, start, end, limit)})

        ws.repeat_once(round_of)
        figures.append(row)
        asked = rig.bench.now()
        rig.bench.version_answers()
        sb.expect(rig.bench.now() - asked <= REST_AFTER_S, "REST is slow right after the load")
    if flip:
        flip_round(rig, max(clients[:2]), each, totals)
    mark = rig.mark()
    rig.check(mark)         # the numbers of every stream went on through the load
    rig.healthy()
    rig.heap_back(before_heap, "after the load")
    return figures


def hammer(rig: sb.Rig, level: sb.Level) -> None:
    clients, each = ((1, 4, 12), 12) if level.deep else ((1, 4), 3)
    totals = {"shots": 0, "503": 0, "stale checks": 0, "rates before": 0}
    summary = []
    for name, keys in LOADS.items():
        if (not level.deep and name not in STANDARD_LOADS) or not set(keys) <= set(rig.keys):
            continue
        try:
            figures = load(rig, keys, clients, each, level.deep or name == STANDARD_LOADS[-1], totals)
        except (sb.Failure, shot.Failure) as exc:
            raise sb.Failure(f"{name}: {exc}") from None
        summary.append({"load": name, "rounds": figures})
        for row in figures:
            detail(f"{name}, {row['clients']} clients: {row['per_second']}/s, median {row['median_s']}s, "
                   f"p99 {row['p99_s']}s, pictures/s {row['fps_before']} before, {row['fps_during']} during")
    share = totals["503"] / max(1, totals["shots"])
    detail(f"{totals['shots']} screenshots, {totals['503']} answered 503 ({share:.1%}), "
           f"{totals['stale checks']} checks of the picture's age")
    sb.expect(not level.deep or totals["stale checks"] >= STALE_CHECKS,
              f"only {totals['stale checks']} checks of the picture's age, {STALE_CHECKS} are wanted")
    path = getattr(rig.args, "summary", None) or str(Path(tempfile.gettempdir()) / "screenshot_hammer.json")
    Path(path).write_text(json.dumps({"totals": totals, "share_503": share, "loads": summary}, indent=2))
    detail(f"summary in {path}")


def beside_transfer(rig: sb.Rig, level: sb.Level) -> None:
    """The encoder needs the CPU for a while, and so does a transfer: neither may wait for the end of the other."""
    slowest = 0.0
    with rig.bench.transfer():
        end = rig.bench.now() + TRANSFER_SECONDS * (4 if level.deep else 1)
        raw = False
        while rig.bench.now() < end:
            asked = rig.bench.now()
            code, body = rig.bench.screenshot(raw, timeout=2 * BESIDE_TRANSFER_S)
            sb.expect(code == 200, f"screenshot answered HTTP {code}: {body[:120]!r}")
            picture_of(rig, raw, body)
            rig.bench.version_answers()
            slowest = max(slowest, rig.bench.now() - asked)
            sb.expect(slowest <= BESIDE_TRANSFER_S, f"a screenshot and a REST call took {slowest:.1f}s beside a file transfer")
            raw = not raw
    detail(f"slowest screenshot with a REST call beside a file transfer: {slowest:.2f}s")


CASES = (("screenshots without a pause under each stream load", hammer, {"shots"}),
         ("screenshots beside a file transfer", beside_transfer, {"shots"}))


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    parser.add_argument("--summary", default=None, help="file for the figures")
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
