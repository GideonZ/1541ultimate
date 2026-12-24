#!/usr/bin/env python3
"""E2E: running streams while the machine changes under them.

All four streams run, and one change after another is made: PAL and NTSC, panning
with automatic mono, the emulated SID, the palette, and at the deep profile the
other video modes, volumes, SID addresses, a second SID, SID and program runners,
reset, CPU speed, scan lines and stream settings. After each the list and the
packets are checked, the Wi-Fi streams against the Ethernet streams, a screenshot
against the new state, and the free heap at the end.

Settings are changed in memory only, read before and put back. Only emulated SIDs
are used; socket, voltage, type and network settings are not touched.

    ./run-tests --suite stream-live-changes u64
"""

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

SUITE = "stream_live_changes_test"
BUDGETS = {"standard": 45.0, "deep": 240.0}
MIXER, ADDRESSING, FILTER = "Audio Mixer", "SID Addressing", "UltiSID Configuration"
MACHINE = "U64 Specific Settings"
SILENCED = ("Vol Socket 1", "Vol Socket 2", "Vol Sampler L", "Vol Sampler R", "Vol Drive 1", "Vol Drive 2",
            "Vol Tape Read", "Vol Tape Write", "Vol UltiSid 2")
FULL = " 0 dB"
SETTINGS = (
    *((MIXER, item) for item in (*SILENCED, "Vol UltiSid 1", "Pan UltiSID 1", "Pan UltiSID 2")),
    (ADDRESSING, "UltiSID 1 Address"), (ADDRESSING, "UltiSID 2 Address"),
    *((FILTER, f"UltiSID 1 {item}") for item in ("Filter Curve", "Filter Resonance", "Combined Waveforms",
                                                  "Digis Level")),
    *((MACHINE, item) for item in ("SID Player Autoconfig", "HDMI Scan lines", "Turbo Control", "CPU Speed")),
    ("Data Streams", "WiFi Audio Channels"), ("Data Streams", "Stream VIC to"),
)
VIDEO_WIFI, AUDIO_WIFI = (sb.VIDEO, sb.WIFI), (sb.AUDIO, sb.WIFI)
VIDEO_OPTIONS = {"palette": 1, "frame_interval": 2}


def setting(rig: sb.Rig, category: str, item: str, value: str) -> bool:
    """Set it where the device has it."""
    if rig.bench.config_get(category, item) is None:
        return False
    rig.bench.config_set(category, item, value)
    return True


def known_mix(rig: sb.Rig) -> None:
    """One emulated SID at $D400 in the middle and nothing else, so that the channels of auto are known."""
    for item in SILENCED:
        setting(rig, MIXER, item, "OFF")
    setting(rig, ADDRESSING, "UltiSID 1 Address", "$D400")
    setting(rig, MIXER, "Vol UltiSid 1", FULL)
    setting(rig, MIXER, "Pan UltiSID 1", "Center")
    rig.centred = True


def run_all(rig: sb.Rig, channels: str = "auto") -> None:
    rig.stop_all()
    mark = rig.mark()
    for key in rig.keys:
        options = VIDEO_OPTIONS if key == VIDEO_WIFI else {"palette": 1} if key[0] == sb.VIDEO else {}
        if key == AUDIO_WIFI:
            # Half rate: a restart that loses it shows. auto is what the panning needs.
            options = {"sample_rate": 24000} | ({"channel_mode": channels} if channels != "auto" else {})
        rig.start(*key, **options)
    rig.check(mark, rig.keys, pictures=3)


def after(rig: sb.Rig, label: str, change) -> None:
    """Make one change and check every stream: during it and after it."""
    before = rig.mark()
    try:
        change()
        rig.check(rig.mark(), pictures=3)
        rig.check_equal(before - sb.DRAIN_S)        # the samples from before the change on
    except sb.Failure as exc:
        raise sb.Failure(f"after {label}: {exc}") from None


def standards(rig: sb.Rig, level: sb.Level) -> None:
    original = rig.standard
    other = "NTSC" if sb.MODE_FAMILY[original] == "PAL" else "PAL"
    for name in (other, original):
        after(rig, f"the change to {name}", lambda n=name: rig.set_standard(n))
        picture_rate(rig, name)


def picture_rate(rig: sb.Rig, name: str) -> None:
    """Over Ethernet every frame arrives, so their rate is the mode's: 50 and 60 differ well beyond a tenth."""
    running = rig.model.get((sb.VIDEO, sb.ETHERNET))
    mark = rig.mark()
    rig.bench.sleep(0.5)        # a rate needs a span of time
    times = [t for t, d in rig.sink_of(running).since(mark) if not sb.sr.is_palette_datagram(d) and d[5] >> 7]
    rate = (len(times) - 1) / (times[-1] - times[0]) if len(times) > 1 else 0.0
    sb.expect(abs(rate - sb.MODE_FPS[name]) <= 0.08 * sb.MODE_FPS[name],
              f"{rate:.1f} pictures a second over Ethernet in {name}")


def panning(rig: sb.Rig, level: sb.Level) -> None:
    def pan(value: str, centred: bool):
        setting(rig, MIXER, "Pan UltiSID 1", value)
        rig.centred = centred

    after(rig, "panning the SID to the left", lambda: pan("Left 5", False))
    after(rig, "panning the SID to the middle", lambda: pan("Center", True))


def different(rig: sb.Rig, category: str, item: str) -> str | None:
    current = rig.bench.config_get(category, item)
    others = [c for c in rig.bench.config_choices(category, item) if c != current] if current is not None else []
    return others[-1] if others else None


def toggled(rig: sb.Rig, category: str, item: str) -> None:
    """To another value and back, streams checked both times."""
    old, new = rig.bench.config_get(category, item), different(rig, category, item)
    if new is None:
        detail(f"left out: the device has no second value of {item}")
        return
    for value in (new, old):
        after(rig, f"{item} set to {value!r}", lambda v=value: setting(rig, category, item, v))


def emulated_sid(rig: sb.Rig, level: sb.Level) -> None:
    items = ("Filter Curve", "Filter Resonance", "Combined Waveforms", "Digis Level")
    for item in items if level.deep else items[:1]:
        toggled(rig, FILTER, f"UltiSID 1 {item}")


def palette(rig: sb.Rig, level: sb.Level) -> None:
    colour = (10, 20, 30)

    def received(wanted: bool):
        for running in rig.model.values():
            if running.stream == sb.VIDEO:
                sink = rig.sink_of(running)
                rig.bench.wait(lambda s=sink: any(sb.sr.is_palette_datagram(d) and (bytes(colour) in d) == wanted
                                                  for _, d in s.log[-200:]), 2.0,
                               f"the {'new' if wanted else 'old'} palette on {sb.NAMES[running.key]}")

    def change():
        rig.bench.set_palette_colour(1, colour)
        received(True)

    try:
        after(rig, "a change of the palette", change)
        if rig.shots:
            code, body = rig.bench.screenshot(False)
            sb.expect(code == 200 and sb.png_of(body).palette[1] == colour,
                      "the PNG screenshot does not have the new colour")
    except sb.Unsupported as exc:
        detail(f"left out: {exc}")
        return
    finally:
        try:
            rig.bench.set_palette_colour(0, None)
        except sb.Unsupported:
            pass


def volumes(rig: sb.Rig, level: sb.Level) -> None:
    def volume(value: str, centred):
        setting(rig, MIXER, "Vol UltiSid 1", value)
        rig.centred = centred
        rig.silent = value == "OFF"

    after(rig, "a lower SID volume", lambda: volume("-6 dB", True))
    after(rig, "the SID volume off", lambda: volume("OFF", None))
    after(rig, "the SID volume on", lambda: volume(FULL, True))


def addresses(rig: sb.Rig, level: sb.Level) -> None:
    def address(value: str, centred):
        if setting(rig, ADDRESSING, "UltiSID 1 Address", value):
            rig.centred = centred
            rig.silent = centred is None    # the voices are at $D400

    after(rig, "the SID unmapped", lambda: address("Unmapped", None))
    after(rig, "the SID moved to $D420", lambda: address("$D420", None))
    after(rig, "the SID back at $D400", lambda: address("$D400", True))


def second_sid(rig: sb.Rig, level: sb.Level) -> None:
    if rig.bench.config_get(ADDRESSING, "UltiSID 2 Address") is None:
        detail("left out: the device has one emulated SID")
        return

    def add():
        setting(rig, ADDRESSING, "UltiSID 2 Address", "$D420")
        setting(rig, MIXER, "Pan UltiSID 2", "Right 5")
        setting(rig, MIXER, "Vol UltiSid 2", FULL)
        rig.centred = False
        for register, value in ((0, 0x00), (1, 0x30), (5, 0x00), (6, 0xF0), (4, 0x21), (24, 0x0F)):
            rig.bench.write(0xD420 + register, bytes((value,)))

    def remove():
        rig.bench.write(0xD424, b"\x00")
        setting(rig, MIXER, "Vol UltiSid 2", "OFF")
        rig.centred = True

    after(rig, "a second SID on the right", add)
    after(rig, "the second SID removed", remove)


def fixed_channels(rig: sb.Rig, level: sb.Level) -> None:
    """stereo and mono keep their format while the panning changes."""
    for channels in ("stereo", "mono"):
        run_all(rig, channels)
        panning(rig, level)
    run_all(rig)


def runners_and_reset(rig: sb.Rig, level: sb.Level) -> None:
    setting(rig, MACHINE, "SID Player Autoconfig", "Disabled")    # it would move SIDs, sockets too

    def tune():
        rig.bench.run_program("sid")

    def program():
        rig.bench.run_program("prg")
        rig.shift = 0
        rig.bench.noise()

    def reset():
        rig.bench.reset()
        rig.bench.sleep(2.0)        # the BASIC screen is drawn; no event tells
        if rig.shots:
            rig.bench.write(0xD020, b"\x02")
            code, body = rig.bench.screenshot(True)
            sb.expect(code == 200, f"screenshot answered HTTP {code}")
            lines, indices = sb.screenshot_picture(body, True)
            sb.expect(lines == rig.lines and indices[4] == 2, "the screenshot does not show the new border colour")
        rig.bench.fixture()
        rig.shift = 0

    before_shots, rig.shots = rig.shots, False      # a tune leaves the screen of its player
    try:
        mark = rig.mark()
        tune()
        rig.check_streams(mark)
    finally:
        rig.shots = before_shots
    after(rig, "run_prg", program)
    after(rig, "a reset and a new border colour", reset)


def picture_settings(rig: sb.Rig, level: sb.Level) -> None:
    toggled(rig, MACHINE, "HDMI Scan lines")
    if setting(rig, MACHINE, "Turbo Control", "Manual"):
        after(rig, "a faster CPU", lambda: setting(rig, MACHINE, "CPU Speed", " 4"))
        after(rig, "the CPU at 1 MHz", lambda: setting(rig, MACHINE, "CPU Speed", " 1"))
        setting(rig, MACHINE, "Turbo Control", "Off")


def stream_settings(rig: sb.Rig, level: sb.Level) -> None:
    """The Data Streams settings are for the next start in the menu."""
    for item, value in (("WiFi Audio Channels", "Mono"), ("Stream VIC to", "239.0.1.99:12000")):
        after(rig, f"{item} set to {value}", lambda i=item, v=value: setting(rig, "Data Streams", i, v))


def quick_and_overlapping(rig: sb.Rig, level: sb.Level) -> None:
    original = rig.standard
    other = "NTSC" if sb.MODE_FAMILY[original] == "PAL" else "PAL"

    def twice():
        rig.set_standard(other)
        rig.set_standard(original)

    after(rig, "two changes of the standard at once", twice)
    for round_ in range(3):
        target = other if round_ % 2 == 0 else original
        key = rig.keys[round_ % len(rig.keys)]
        mark = rig.mark()
        sb.parallel([lambda t=target: rig.set_standard(t), lambda k=key: (rig.stop(*k), rig.start(*k))])
        try:
            rig.check(mark, (key,))
        except sb.Failure as exc:
            raise sb.Failure(f"a change to {target} while {sb.NAMES[key]} stops and starts: {exc}") from None
    if rig.standard != original:
        after(rig, "the change back", lambda: rig.set_standard(original))


def video_modes(rig: sb.Rig, level: sb.Level) -> None:
    original = rig.standard
    for name in [m for m in rig.bench.config_choices(*ws.SYSTEM_MODE) if m != original] + [original]:
        name = name.strip()
        if name in sb.MODE_LINES:
            after(rig, f"the change to {name}", lambda n=name: rig.set_standard(n))


def heap_after(rig: sb.Rig, level: sb.Level) -> None:
    before = rig.heap_before
    run_all(rig)
    rig.healthy()
    rig.heap_back(before, "after the changes")


STANDARD_STEPS = (standards, panning, emulated_sid, palette)
DEEP_STEPS = (video_modes, quick_and_overlapping, volumes, addresses, second_sid, fixed_channels, picture_settings,
              stream_settings, runners_and_reset)


def changes(rig: sb.Rig, level: sb.Level) -> None:
    known_mix(rig)
    rig.stop_all()
    rig.heap_before = rig.bench.heap()
    run_all(rig)
    steps = STANDARD_STEPS + (DEEP_STEPS if level.deep else ())
    for step in steps:
        step(rig, level)
    heap_after(rig, level)
    detail(f"{len(steps)} groups of changes with all streams running")


CASES = (("every stream while the machine changes under it", changes, set()),)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    sb.add_bench_arguments(parser)
    return sb.main(SUITE, parser, CASES, BUDGETS, (suite_ok, suite_fail, suite_skip), settings=SETTINGS, argv=argv)


if __name__ == "__main__":
    raise SystemExit(main())
