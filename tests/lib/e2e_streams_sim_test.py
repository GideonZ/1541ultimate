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
import math
import os
import signal
import socket
import struct
import sys
import threading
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
from report import check, check_skip, check_start, detail, format_exception, suite_fail, suite_ok  # noqa: E402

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
    ("sends_twice", "states", "the device sends one Wi-Fi packet in sixteen twice"),
    ("number_twice", "states", "two different Wi-Fi packets have the same number"),
    ("wrong_sample", "states", "one Wi-Fi sample differs from the Ethernet sample"),
    ("wrong_pixel", "states", "the Wi-Fi picture differs from the Ethernet picture"),
    ("old_screenshot", "hammer", "a screenshot shows the picture before the last change"),
    ("torn_screenshot", "hammer", "a screenshot holds two pictures"),
    ("shot_leaks", "hammer", "every screenshot keeps 4 KB"),
    ("shot_503", "hammer", "one screenshot in five is refused, with one client too"),
    ("shot_500_under_load", "hammer", "a screenshot fails with 500 while two streams run"),
    ("shot_waits_for_transfer", "hammer", "a screenshot is not encoded while a file is transferred"),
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
    ("burst_loss", "changes", "40 Ethernet video packets are lost at once, well into a run"),
    ("shot_503_contended", "hammer", "a screenshot is refused whenever another one is being asked for"),
    ("video_debug_race", "races", "a video start over REST and a debug start over DMA end each other"),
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
    if suite in ("options", "changes"):     # their main() switches it on
        bench.ram[sim_device.UCI] = "Enabled"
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


def run_main(suite: str, defects: tuple = (), case: str = "", interrupt: bool = False) -> tuple:
    """The suite's own main() with the stand-in in place of the device: (exit code, bench, output)."""
    bench = sim_device.SimBench(defects=set(defects))
    before = dict(bench.ram)
    module = importlib.import_module(MODULES[suite])
    saved = sb.DeviceBench, sb.UltimateApi, module.CASES, os.environ.get("E2E_PROFILE")
    sb.DeviceBench = lambda *_: bench
    sb.UltimateApi = lambda *_: SimpleNamespace(machine=SimpleNamespace(close_menu_from_anywhere=lambda: None))
    os.environ["E2E_PROFILE"] = "standard"
    module.CASES = tuple(c for c in module.CASES if case in c[0])
    if interrupt:
        call, main_thread = bench.stream_call, threading.main_thread()

        def interrupting(*args):
            answer = call(*args)
            if threading.current_thread() is not main_thread and interrupting.first:
                interrupting.first = False
                os.kill(os.getpid(), signal.SIGINT)
            return answer
        interrupting.first = True
        bench.stream_call = interrupting
    out = io.StringIO()
    try:
        with contextlib.redirect_stdout(out):
            code = module.main(["-H", "stand-in"] + (["--summary", os.devnull] if suite == "hammer" else []))
    except KeyboardInterrupt:
        code = "interrupted"
    finally:
        sb.DeviceBench, sb.UltimateApi, module.CASES = saved[:3]
        if saved[3] is None:
            del os.environ["E2E_PROFILE"]
        else:
            os.environ["E2E_PROFILE"] = saved[3]
    bench.changed = sorted(k for k, v in bench.ram.items() if before[k] != v)
    return code, bench, out.getvalue()


def left_clean(bench, out: str) -> None:
    sb.expect(not bench.streams, f"streams left running: {sorted(bench.streams)}: {out[-600:]}")
    sb.expect(not bench.changed, f"settings left changed: {bench.changed}: {out[-600:]}")
    sb.expect(list(bench.colours) == list(sim_device.DEFAULT_COLOURS), f"the palette is left changed: {out[-600:]}")


def after_a_failure() -> None:
    for defects, case in ((("palette_not_on_ethernet",), "palette packets"), (("wifi_silent",), ""),
                          (("stop_fails",), "")):
        suite = "options" if case else "states"
        code, bench, out = run_main(suite, defects, case)
        sb.expect(code == 1, f"{defects}: exit code {code}: {out[-600:]}")
        if "stop_fails" in defects:
            sb.expect(sorted(bench.streams) == [("video", "wifi")] and "stop Wi-Fi video" in out,
                      f"one failed stop: still running {sorted(bench.streams)}: {out[-600:]}")
            bench.streams.clear()
        left_clean(bench, out)


def after_an_interrupt() -> None:
    # A shell starts a command in the background with this signal ignored.
    before = signal.signal(signal.SIGINT, signal.default_int_handler)
    try:
        code, bench, out = run_main("races", case="PAL and NTSC", interrupt=True)
    finally:
        signal.signal(signal.SIGINT, before)
    sb.expect(code == "interrupted", f"exit code {code}: {out[-600:]}")
    time.sleep(0.3)         # a thread that is still alive would start a stream now
    left_clean(bench, out)


def failed_read_and_busy_start() -> None:
    code, bench, out = run_main("changes", ("setting_read_fails",))
    sb.expect(code == 1 and "Vol Drive 1" in out, f"a setting that cannot be read: exit code {code}: {out[-600:]}")
    sb.expect(not bench.changed and not bench.flash_writes, f"changed all the same: {bench.changed}")
    code, bench, out = run_main("states", ("wifi_start_busy",))
    sb.expect(code == 1 and "503" in out, f"a start that always answers 503: exit code {code}: {out[-600:]}")


def repeated_packets() -> None:
    """A copy counts as one of the network only over Wi-Fi: an Ethernet stream that starts again soon
    sends the same first packets of a still picture again."""
    for interface, kept in ((sb.WIFI, 2), (sb.ETHERNET, 3)):
        sink = sb.Sink("", interface)
        for data, now in ((b"one", 0.0), (b"one", 0.001), (b"two", 0.002)):
            sink.feed(data, now)
        sb.expect((len(sink.log), len(sink.repeated)) == (kept, 3 - kept), f"{interface}: {sink.log}, {sink.repeated}")


def two_restarts() -> None:
    """Two changes of the standard at once start the Wi-Fi video twice, and the first may send packet 0 only.
    The frame number, which may have a high byte, does not make the second packet 0 a repeat of the first."""
    for frame in (5, 0x305):
        rig = sb.Rig(SimpleNamespace(now=lambda: 1.0))
        running = sb.Running(sb.VIDEO, sb.WIFI, "192.0.2.1:11000")
        sink = rig.sinks["test"] = sb.Sink(running.ip, sb.WIFI)
        rig.sink_of = lambda _: sink
        rig.restarted.add(running.key)
        for at, (number, shown) in enumerate(((7, frame - 1), (0, frame), (0, frame + 1), (1, frame + 1), (2, frame + 2))):
            sink.feed(struct.pack("<HH", number, shown) + bytes(12), at / 100)
        kept = rig.check_numbers(running, 0.0, fresh=False)
        sb.expect([sb.number_of(d) for d in kept] == [0, 1, 2], f"frame {frame}: {len(kept)} packets kept")


def packet_under_way_at_a_stop() -> None:
    """The last packet of a stopped stream may arrive after the next mark and the next start.
    One that comes much later is an error."""
    for arrives, allowed in ((1.003, True), (1.0 + sb.DRAIN_S + 0.05, False)):
        clock = SimpleNamespace(now=1.0)
        bench = SimpleNamespace(now=lambda c=clock: c.now)
        bench.wait = lambda *_, c=clock: setattr(c, "now", 2.0)
        rig = sb.Rig(bench)
        key = (sb.AUDIO, sb.ETHERNET)
        sink = rig.sinks["test"] = sb.Sink("192.0.2.1:11001", sb.ETHERNET)
        rig.model[key] = sb.Running(*key, sink.address)
        rig.stopped(*key)
        clock.now = 1.001
        mark = rig.mark()
        rig.started(sb.Running(sb.AUDIO, sb.WIFI, "192.0.2.1:12001"))
        sink.feed(bytes(100), arrives)
        try:
            rig.check_silence(mark)
        except sb.Failure as exc:
            sb.expect(not allowed, f"a packet {arrives - 1.0:.3f} s after the stop: {exc}")
        else:
            sb.expect(allowed, f"a packet {arrives - 1.0:.3f} s after the stop is not reported")


def raced_starts() -> None:
    """The clients of the race case, one after the other in a fixed order. A Wi-Fi start that replaces a
    running stream and then sends nothing is found; a stop as the last request is no fault."""
    races = importlib.import_module(MODULES["races"])

    class Silent(sim_device.SimBench):
        racing = dead = False

        def begin(self, stream, interface, ip, options, origin):
            replaced = (stream, interface) in self.streams
            super().begin(stream, interface, ip, options, origin)
            if self.dead and self.racing and interface == "wifi" and replaced:
                self.streams[stream, interface].next_at = math.inf

    parallel = sb.parallel
    for dead, order in ((True, (0, 1, 2)), (False, (1, 2, 0))):
        bench = Silent()
        bench.dead = dead
        rig = sb.Rig(bench)

        def in_order(clients, order=order, bench=bench):
            bench.racing = True
            for index in order:
                clients[index]()
            bench.racing = False

        sb.parallel = in_order
        try:
            with contextlib.redirect_stdout(io.StringIO()):
                rig.setup()
                races.contention(rig, sb.Level("standard"))
        except sb.Failure as exc:
            sb.expect(dead, f"clients in the order {order}: {exc}")
        else:
            sb.expect(not dead, "a raced start that sends nothing is not found")
        finally:
            sb.parallel = parallel


def netmasks() -> None:
    """The netmask of the interface whose subnet holds this computer, from the network target."""
    interfaces = [bytes((10, 0, 0, 5, 255, 255, 255, 0, 10, 0, 0, 1)),
                  bytes((172, 16, 4, 9, 255, 255, 240, 0, 172, 16, 0, 1))]

    class FakeUci:
        def __init__(self, _machine) -> None:
            pass

        def transact(self, command: bytes):
            data = bytes([len(interfaces)]) if command[1] == 2 else interfaces[command[2]]
            return SimpleNamespace(data=data, status_text=b"00,OK")

    original = sb.uci_lib.Uci, sb.uci_lib.interface_present
    bench = sb.DeviceBench(SimpleNamespace(machine=None, target=SimpleNamespace(video_group="239.0.1.64")),
                           "172.16.2.3", None)
    try:
        sb.uci_lib.Uci, sb.uci_lib.interface_present = FakeUci, lambda _uci: True
        for address, mask in (("172.16.2.3", "255.255.240.0"), ("10.0.0.77", "255.255.255.0"),
                              ("192.168.1.2", None)):
            sb.expect(bench.netmask(address) == mask, f"netmask towards {address}: {bench.netmask(address)}")
        sb.uci_lib.interface_present = lambda _uci: False
        sb.expect(bench.netmask("10.0.0.77") is None, "a netmask without the command interface")
    finally:
        sb.uci_lib.Uci, sb.uci_lib.interface_present = original
    options = importlib.import_module(MODULES["options"])
    for mask, wanted in (("255.255.254.0", "192.0.3.255"), (None, None)):
        rig = sb.Rig(sim_device.SimBench(mask=mask))
        got = options.subnet_broadcast(rig)
        sb.expect((got, len(rig.skips)) == (wanted, int(wanted is None)), f"netmask {mask}: {got}, {rig.skips}")


def device_bench_parts() -> None:
    """What DeviceBench itself does, which the stand-in replaces."""
    def bench_with(code: int, body: bytes):
        rest = SimpleNamespace(request=lambda *a, **k: (code, {}, body))
        api = SimpleNamespace(rest=rest, target=SimpleNamespace(video_group="239.0.1.64"))
        return sb.DeviceBench(api, "192.0.2.1", None)

    sb.expect(bench_with(404, b"").config_get("A", "B") is None, "an unknown category")
    sb.expect(bench_with(200, b'{"A": {}}').config_get("A", "B") is None, "an unknown item")
    sb.expect(bench_with(200, b'{"A": {"B": {"current": "x"}}}').config_get("A", "B") == "x", "a setting")
    try:
        bench_with(503, b"").config_get("A", "B")
    except sb.Failure:
        pass
    else:
        raise sb.Failure("a failed read is taken for a setting that does not exist")


def receiver_bindings() -> None:
    for interface, group in ((sb.WIFI, ""), (sb.ETHERNET, "239.0.1.64")):
        sink = sb.Sink("", interface)
        receiver = sb.Receiver(sink, interface, 0, group or "239.0.1.64", interface)
        try:
            multicast_all = receiver._sock.getsockopt(socket.IPPROTO_IP, getattr(socket, "IP_MULTICAST_ALL", 49))
            sb.expect(multicast_all == 0, f"the {interface} receiver takes groups it has not joined")
            sb.expect(receiver._sock.getsockname()[0] == ("0.0.0.0" if interface == sb.WIFI else group),
                      f"the {interface} receiver is bound to {receiver._sock.getsockname()[0]}")
        finally:
            receiver._sock.close()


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
            with check("a raced start that sends nothing is found, and a last stop is no fault"):
                raced_starts()
            with check("a failure leaves no stream, setting or palette behind"):
                after_a_failure()
            with check("an interrupt with clients running restores as well"):
                after_an_interrupt()
            with check("a setting that cannot be read, and a start that always answers 503"):
                failed_read_and_busy_start()
            with check("settings are read as they have to be"):
                device_bench_parts()
                netmasks()
                repeated_packets()
                two_restarts()
            label = "receivers bind to the right address and multicast group"
            if sys.platform != "linux":
                check_start(label)
                check_skip("IP_MULTICAST_ALL requires Linux")
            else:
                with check(label):
                    receiver_bindings()
            with check("a packet that was on its way when its stream stopped"):
                packet_under_way_at_a_stop()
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
