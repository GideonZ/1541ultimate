#!/usr/bin/env python3
"""E2E: the screenshot call, alone and during streams, and palette changes.

`GET /v1/machine:screenshot` answers a PNG of 4 bits per pixel whose colour table is the
active palette; `?format=raw` answers the grab buffer, 192 bytes a line with the left pixel
in the low nibble. The picture is 384 x 272 in PAL and 384 x 240 in NTSC.

  screenshot  no stream running: raw and PNG agree, the picture is the colour bars the
              test program draws and the same picture the wired stream carries, and the
              PNG palette is the palette the wired stream announces
  streams     repeated screenshots from several HTTP clients at once while Wi-Fi audio
              and video stream: no picture is torn (a flip picture is one colour in
              every screenshot and every frame), the stream keeps delivering frames and
              audio, and every request is answered
  palette     a palette change made through the command interface reaches the Wi-Fi and
              the wired receiver as a palette packet with a new generation, the same on
              both, and the PNG palette follows; the pixel data of the pictures do
              not change, because the stream carries colour indices

Each case runs in PAL and in NTSC when the device can switch. A device without the screenshot
call, or without Wi-Fi streaming where a case needs it, makes the case skip.

    ./run-tests --suite screenshot u64
"""

import argparse
import statistics
import sys
import threading
import time
from itertools import pairwise
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import screenshot_decode as shot  # noqa: E402
import stream_receiver as sr  # noqa: E402
import uci as uci_lib  # noqa: E402
import wifi_stream as ws  # noqa: E402
from wifi_stream import expect  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, detail, format_exception, suite_fail,  # noqa: E402
                    suite_ok, suite_skip)

SUITE = "screenshot_test"

SCREENSHOT_TIMEOUT_SECONDS = ws.SCREENSHOT_TIMEOUT_SECONDS
CLIENTS = 4
REQUESTS_PER_CLIENT = 8
# A screenshot delays the stream by about one frame, and requests are served one at a
# time, so with four clients a stream can wait for four grabs in a row.
MAX_FRAME_GAP_S = 1.0
SETTLE_SECONDS = 1.0



fetch = ws.fetch_screenshot
decode = ws.decode_screenshot


def expect_picture(lines: int, indices: bytes, height: int, what: str) -> None:
    expect(height == lines, f"{what} has {height} lines, expected {lines}")
    problems = ws.bars_errors(indices, lines)
    expect(not problems, f"{what} is not the bars picture: {problems}")


# ---------------------------------------------------------------- palettes --


def wired_palette(api: UltimateApi, address: str) -> sr.PalettePacket:
    """The palette a wired video stream announces, from a short stream of its own."""
    with ws.Run(api, address) as run:
        video = run.video(wifi=False, palette=1)
        ws.wait_until(lambda: video.latest_palette is not None, ws.PALETTE_SECONDS,
                      "a palette packet on the wired stream")
        return video.latest_palette


# --------------------------------------------------------------- screenshots --


def case_screenshot(api: UltimateApi, address: str, standard: str) -> None:
    lines = ws.lines_of(standard)
    ws.load_fixture(api, ws.MODE_BARS)
    with check(f"{standard}: the picture on the wired stream, for comparison"), \
            ws.Run(api, address) as run:
        video = run.video(wifi=False)
        ws.wait_until(lambda: video.snapshot().frames_complete >= 3, 5.0, "three wired frames")
        reference = video.frames()[-1]
        expect_picture(lines, reference.indices, reference.height, "the wired frame")
    with check(f"{standard}: a raw screenshot is the bars picture of the stream"):
        height, indices = shot.parse_raw(fetch(api, raw=True))
        expect_picture(lines, indices, height, "the raw screenshot")
        expect(indices == reference.indices, "the raw screenshot differs from the wired frame of "
                                             "the same static picture")
    with check(f"{standard}: the PNG is the same picture"):
        bitmap = shot.parse_png(fetch(api, raw=False))
        expect(bitmap.height == lines and bitmap.indices == indices,
               "the PNG pixels differ from the raw screenshot")
        detail("colour table: " + " ".join(f"{r:02x}{g:02x}{b:02x}" for r, g, b in bitmap.palette[:4]) + " ...")
    with check(f"{standard}: a browser can show the PNG, and raw is a download"):
        for params, content_type, disposition in ((None, "image/png", "inline"),
                                                  ({"format": "raw"}, "application/octet-stream", "attachment")):
            _, headers, _ = api.rest.request("GET", ws.SCREENSHOT_PATH, params=params)
            got = {name.lower(): value for name, value in headers.items()}
            expect(got.get("content-type") == content_type
                   and got.get("content-disposition", "").startswith(disposition)
                   and got.get("cache-control") == "no-store", f"{params}: {got}")
    with check(f"{standard}: the PNG palette is the palette of the wired stream"):
        packet = wired_palette(api, address)
        expect(bitmap.palette == packet.colours,
               f"PNG palette {bitmap.palette[:3]}..., palette packet {packet.colours[:3]}...")
    with check(f"{standard}: ten screenshots in a row are the same picture"):
        for index in range(10):
            same = decode(fetch(api, raw=index % 2 == 0), index % 2 == 0, lines) == indices
            expect(same, f"screenshot {index} differs")
    with check(f"{standard}: a screenshot does not start a stream"), ws.Run(api, address) as run:
        video = run.video(wifi=False)
        ws.stop_stream(api, "video", wifi=False)
        time.sleep(0.5)
        before = video.snapshot().datagrams
        fetch(api, raw=True)
        time.sleep(0.5)
        expect(video.snapshot().datagrams == before, "a screenshot restarted a stopped stream")


class Client(threading.Thread):
    """One HTTP client taking screenshots as fast as it is answered."""

    def __init__(self, api: UltimateApi, index: int, count: int, raw_first: bool) -> None:
        super().__init__(name=f"client-{index}", daemon=True)
        self.api = api
        self.count = count
        self.raw_first = raw_first
        self.results: list[tuple[bool, float, bytes]] = []
        self.error: str | None = None

    def run(self) -> None:
        try:
            for index in range(self.count):
                raw = (index % 2 == 0) == self.raw_first
                started = time.monotonic()
                body = fetch(self.api, raw)
                self.results.append((raw, time.monotonic() - started, body))
        except (Failure, OSError, ws.Unsupported) as exc:
            self.error = format_exception(exc)


def burst(api: UltimateApi) -> tuple[list[Client], float, float]:
    clients = [Client(UltimateApi(api.host, api.rest.password, api.rest.timeout), index,
                      REQUESTS_PER_CLIENT, raw_first=index % 2 == 0) for index in range(CLIENTS)]
    started = time.monotonic()
    for client in clients:
        client.start()
    for client in clients:
        client.join(SCREENSHOT_TIMEOUT_SECONDS * REQUESTS_PER_CLIENT)
    ended = time.monotonic()
    expect(not any(client.is_alive() for client in clients), "a screenshot client never finished")
    errors = [client.error for client in clients if client.error]
    expect(not errors, f"screenshot requests failed: {errors[:2]}")
    return clients, started, ended


def stream_kept_running(ctx_label: str, video: sr.VideoReceiver, audio: sr.AudioReceiver,
                        started: float, ended: float, max_loss: float, limit) -> None:
    frames = video.frame_times_between(started, ended)
    if len(frames) < 2:
        limit(False, f"{ctx_label}: {len(frames)} frames completed during the screenshots")
        return
    gaps = [b - a for a, b in pairwise(frames)]
    limit(max(gaps) <= MAX_FRAME_GAP_S, f"{ctx_label}: the stream stood still for {max(gaps):.2f}s")
    stats = audio.snapshot()
    limit(stats.packet_loss <= max_loss and stats.max_interarrival_s <= 0.25,
           f"{ctx_label}: audio lost {stats.sequence.missing} packets {stats.sequence.gaps[:20]} at "
           f"{sr.rate_text(stats)}, video lost {video.snapshot().sequence.missing} at "
           f"{sr.rate_text(video.snapshot())}, longest wait "
           f"{stats.max_interarrival_s * 1000:.0f} ms")
    detail(f"{ctx_label}: {len(frames)} frames in {ended - started:.1f}s, longest gap "
           f"{max(gaps) * 1000:.0f} ms, audio missing {stats.sequence.missing} at {sr.rate_text(stats)}, "
           f"video {sr.rate_text(video.snapshot())}")


def case_streams(api: UltimateApi, address: str, standard: str, max_loss: float) -> None:
    lines = ws.lines_of(standard)
    ws.load_fixture(api, ws.MODE_BARS)
    def bars(limit) -> None:
        with ws.Run(api, address) as run:
            video = run.video()
            audio = run.audio()
            ws.wait_until(lambda: video.snapshot().frames_complete >= 3, 5.0, "Wi-Fi frames")
            clients, started, ended = burst(api)
            reference = video.frames()[-1]
            expect_picture(lines, reference.indices, reference.height, "the streamed frame")
            for client in clients:
                for raw, _, body in client.results:
                    expect(decode(body, raw, lines) == reference.indices,
                           f"{client.name}: a {'raw' if raw else 'PNG'} screenshot differs from the "
                           f"streamed frame of a static picture")
            latencies = [seconds for client in clients for _, seconds, _ in client.results]
            detail(f"{len(latencies)} screenshots, {statistics.median(latencies) * 1000:.0f} ms median, "
                   f"{max(latencies) * 1000:.0f} ms longest, {ended - started:.1f}s in all")
            stream_kept_running("bars", video, audio, started, ended, max_loss, limit)

    with check(f"{standard}: {CLIENTS} clients take screenshots during Wi-Fi audio and video"):
        ws.repeat_once(bars)

    def flip(limit) -> None:
        with ws.Run(api, address) as run:
            log = ws.FrameLog()
            video = run.video()
            video.on_frame = log
            audio = run.audio()
            ws.wait_until(lambda: video.snapshot().frames_complete >= 3, 5.0, "Wi-Fi frames")
            clients, started, ended = burst(api)
            flips = [_flip_or_none(frame) for frame in log.decoded()]
            seen = set()
            for client in clients:
                for raw, _, body in client.results:
                    seen.add(ws.flip_colour(decode(body, raw, lines)))
            expect(None not in flips, "a streamed frame was torn")
            expect(seen <= set(ws.FLIP_COLOURS), f"screenshot colours {seen}")
            detail(f"screenshot colours seen {sorted(seen)}, {len(flips)} streamed frames all one colour")
            stream_kept_running("flip", video, audio, started, ended, max_loss, limit)

    ws.load_fixture(api, ws.MODE_FLIP)
    with check(f"{standard}: screenshots of a picture that changes every frame are never torn"):
        ws.repeat_once(flip)


def _flip_or_none(frame: sr.Frame) -> int | None:
    try:
        return ws.flip_colour(frame.indices)
    except Failure:
        return None


# ----------------------------------------------------------------- palettes --


def case_palette(api: UltimateApi, address: str, standard: str) -> None:
    lines = ws.lines_of(standard)
    command_interface = api.configs.current(ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE)
    api.configs.set(ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE, "Enabled")
    uci = uci_lib.Uci(api.machine)
    original = None
    try:
        ws.load_fixture(api, ws.MODE_BARS)
        if not uci_lib.interface_present(uci):
            raise Failure("the command interface does not answer after it was enabled")
        original = ws.uci_palette(uci, ws.CTRL_GET_PALETTE)
        expect(len(original) == 48, f"GET_PALETTE returned {len(original)} bytes")
        with ws.Run(api, address) as run:
            wired = run.video(wifi=False, palette=1)
            wifi = run.video(wifi=True, palette=1)
            both = {"wired": wired, "Wi-Fi": wifi}
            with check(f"{standard}: both streams announce the active palette"):
                current = ws.triples(original)
                ws.await_palette("the active palette", both, -1, current)
                for name, receiver in both.items():
                    detail(f"{name}: generation {receiver.latest_palette.generation}")
                expect(wired.latest_palette == wifi.latest_palette,
                       f"the streams announce generation {wired.latest_palette.generation} and "
                       f"{wifi.latest_palette.generation}, or different colours")
                ws.wait_until(lambda: all(r.snapshot().frames_complete > 0 for r in both.values()),
                              5.0, "a frame on every receiver")
                pictures = {name: r.frames()[-1].packed for name, r in both.items()}
                expect(pictures["wired"] == pictures["Wi-Fi"], "the two streams carry different pictures")
                expect(shot.parse_png(fetch(api, False)).palette == current,
                       "the PNG palette is not the active palette")
            before = {name: r.latest_palette.generation for name, r in both.items()}
            with check(f"{standard}: a new palette reaches both receivers and the PNG"):
                fresh = tuple(((17 * i + 40) & 255, (255 - 13 * i) & 255, (29 * i + 7) & 255)
                              for i in range(16))
                ws.uci_palette(uci, ws.CTRL_SET_PALETTE, ws.flat(fresh))
                arrived = ws.await_palette("the new palette", both, before["wired"], fresh)
                expect(arrived["wired"].generation == arrived["Wi-Fi"].generation,
                       f"generations differ: {arrived['wired'].generation} and {arrived['Wi-Fi'].generation}")
                expect(shot.parse_png(fetch(api, False)).palette == fresh,
                       "the PNG palette did not follow the palette change")
                for name, receiver in both.items():
                    expect(receiver.snapshot().palette_generations[-1] != before[name], f"{name}: no new generation")
                    expect(not receiver.snapshot().malformed, f"{name}: malformed packets")
            with check(f"{standard}: the pictures carry the same colour indices after the change"):
                for name, receiver in both.items():
                    frame = receiver.frames()[-1]
                    expect_picture(lines, frame.indices, frame.height, f"the {name} frame")
                    expect(frame.packed == pictures[name], f"{name}: the pixel data changed with the palette")
            with check(f"{standard}: one changed colour is announced as a new generation"):
                previous = arrived["wired"].generation
                single = list(fresh)
                single[3] = (1, 2, 3)
                ws.uci_palette(uci, ws.CTRL_SET_PALETTE_COLOR, bytes([3, 1, 2, 3]))
                arrived = ws.await_palette("the changed colour", both, previous, tuple(single))
                expect(arrived["wired"].generation == arrived["Wi-Fi"].generation, "generations differ")
            with check(f"{standard}: a reset palette is announced"):
                previous = arrived["wired"].generation
                ws.uci_palette(uci, ws.CTRL_RESET_PALETTE)
                deadline = time.monotonic() + ws.PALETTE_SECONDS
                while time.monotonic() < deadline and not all(
                        r.latest_palette.generation != previous for r in both.values()):
                    time.sleep(0.05)
                for name, receiver in both.items():
                    expect(receiver.latest_palette.generation != previous, f"{name}: no new generation")
                expect(wired.latest_palette.colours == wifi.latest_palette.colours,
                       "the two streams announce different palettes after the reset")
                expect(shot.parse_png(fetch(api, False)).palette == wired.latest_palette.colours,
                       "the PNG palette differs from the announced palette")
        with check(f"{standard}: without palette=1 no palette packet is sent"), ws.Run(api, address) as run:
            video = run.video()
            time.sleep(SETTLE_SECONDS)
            ws.uci_palette(uci, ws.CTRL_SET_PALETTE, ws.flat(tuple(((9 * i) & 255, 0, 255 - i) for i in range(16))))
            time.sleep(2.5)
            stats = video.snapshot()
            expect(stats.palette_packets == 0 and stats.frames_complete > 1,
                   f"{stats.palette_packets} palette packets without palette=1")
    finally:
        if original is not None:
            ws.restore_step("restore the palette", lambda: ws.uci_palette(uci, ws.CTRL_SET_PALETTE, original))
        ws.restore_step("restore the command interface",
                      lambda: api.configs.set(ws.CONFIG_CATEGORY, ws.CONFIG_COMMAND_INTERFACE, command_interface))


# --------------------------------------------------------------------- main --

CASES = ("screenshot", "streams", "palette")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--case", choices=CASES, default="screenshot")
    parser.add_argument("--standard", choices=("both", "PAL", "NTSC"), default="both")
    parser.add_argument("--receiver", default=None,
                        help="address of this host as the device reaches it over Wi-Fi")
    parser.add_argument("--max-loss", type=float, default=0.005,
                        help="audio packet loss accepted during screenshots (default: %(default)s)")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    original = ws.current_standard(api)
    failure = skipped = ""
    try:
        fetch(api, raw=True)
        if args.case in ("streams", "palette"):
            ws.require_wifi(api, address)
        for standard in ws.standards(api, args.standard):
            if standard != ws.current_standard(api):
                ws.set_standard(api, standard)
            detail(f"video standard {standard}")
            if args.case == "screenshot":
                case_screenshot(api, address, standard)
            elif args.case == "streams":
                case_streams(api, address, standard, args.max_loss)
            else:
                case_palette(api, address, standard)
    except ws.Unsupported as exc:
        skipped = str(exc)
    except (Failure, OSError) as exc:
        failure = format_exception(exc)
    finally:
        if original is not None and original != ws.current_standard(api):
            ws.restore_step("restore the video standard", lambda: ws.set_standard(api, original))
    return ws.close_suite(SUITE, (suite_ok, suite_fail, suite_skip), failure, skipped)


if __name__ == "__main__":
    raise SystemExit(main())
