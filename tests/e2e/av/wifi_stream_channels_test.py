#!/usr/bin/env python3
"""E2E: the Wi-Fi sound is mono while left and right are practically the same, and stereo otherwise.

The audio mixer places the emulated SID, in RAM only, and is put back afterwards. A SID tune of one
loud tone plays, and the mono flag of every packet is read:

  centred       UltiSID in the centre, sockets off: every `auto` packet is mono
  left          UltiSID 1 left: every loud `auto` packet is stereo
  held          `stereo` and `mono` hold in both settings
  quiet sockets UltiSID in the centre, sockets at 0 dB and not written to: at least 99% mono

For the last one the SIDs in the sockets are moved to no address, so that they add only their noise.

    ./run-tests --suite wifi-stream-channels u64
"""

import argparse
import sys
import time
from pathlib import Path

# The one stanza that puts the shared library on sys.path; see tests/lib/bootstrap.py.
sys.path.insert(0, str(next(p for p in Path(__file__).resolve().parents
                            if (p / "tests" / "lib").is_dir()) / "tests" / "lib"))
import bootstrap  # noqa: E402,F401
import cli  # noqa: E402

import stream_receiver as sr  # noqa: E402
import wifi_stream as ws  # noqa: E402
from api import UltimateApi  # noqa: E402
from report import (Failure, check, detail, format_exception, suite_fail,  # noqa: E402
                    suite_ok, suite_skip, teardown_step)

SUITE = "wifi_stream_channels_test"

MIXER = "Audio Mixer"
ADDRESSING = "SID Addressing"
# The settings of every case: the first UltiSID alone, in the centre.
CENTRED = {
    (MIXER, "Vol UltiSid 1"): " 0 dB", (MIXER, "Pan UltiSID 1"): "Center",
    (MIXER, "Vol UltiSid 2"): "OFF", (MIXER, "Vol Socket 1"): "OFF", (MIXER, "Vol Socket 2"): "OFF",
    (MIXER, "Vol Sampler L"): "OFF", (MIXER, "Vol Sampler R"): "OFF", (MIXER, "Vol Drive 1"): "OFF",
    (MIXER, "Vol Drive 2"): "OFF", (MIXER, "Vol Tape Read"): "OFF", (MIXER, "Vol Tape Write"): "OFF",
    (ADDRESSING, "UltiSID 1 Address"): "$D400",
}
LEFT = {(MIXER, "Pan UltiSID 1"): "Left 5"}
QUIET_SOCKETS = {(ADDRESSING, "SID Socket 1 Address"): "Unmapped", (ADDRESSING, "SID Socket 2 Address"): "Unmapped",
                 (MIXER, "Vol Socket 1"): " 0 dB", (MIXER, "Vol Socket 2"): " 0 dB"}
LOUD = 1000             # the largest sample of a packet that counts as loud
LOUD_SHARE = 0.9        # of the packets, so that a silent stream cannot pass
QUIET_MONO_SHARE = 0.99
SECONDS = 3.0


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


def play_tone(api: UltimateApi) -> None:
    """Three voices with a sawtooth at full volume, sustained."""
    for voice, high in enumerate((0x1C, 0x24, 0x2B)):
        base = 0xD400 + 7 * voice
        api.machine.writemem(base, bytes((0x00, high, 0x00, 0x00, 0x00, 0x00, 0xF0)))
        api.machine.writemem(base + 4, bytes((0x21,)))
    api.machine.writemem(0xD418, bytes((0x0F,)))


def packets(api: UltimateApi, address: str, **options) -> tuple[sr.AudioStats, list[tuple[bool, bool]]]:
    """Whether each packet of a short stream is mono and whether it is loud."""
    seen: list[tuple[bool, bool]] = []

    def note(data: bytes, _now: float) -> None:
        try:
            _, pairs, mono = sr.decode_sound(data)
        except sr.StreamFormatError:
            return  # counted as malformed by the receiver
        seen.append((mono, max(abs(value) for pair in pairs for value in pair) > LOUD))

    with ws.Run(api, address) as run:
        audio = run.audio(**options)
        time.sleep(0.3)
        audio.begin_measurement()
        audio.tap = note
        time.sleep(SECONDS)
        audio.tap = None
        stats = audio.snapshot()
    expect(stats.datagrams > 0 and seen, "no sound packet arrived")
    expect(not stats.malformed, f"{stats.malformed} malformed packets: {stats.errors}")
    fault = ws.format_faults(stats, options)
    expect(fault is None, fault)
    loud = sum(loud for _, loud in seen)
    expect(loud >= LOUD_SHARE * len(seen), f"only {loud} of {len(seen)} packets hold the tone: it is not heard")
    detail(f"{options or 'defaults'}: {sum(mono for mono, _ in seen)} of {len(seen)} packets mono, {loud} loud")
    return stats, seen


def cases(api: UltimateApi, address: str, apply) -> None:
    for label, settings in (("centred", {}), ("left", LEFT)):
        apply({**CENTRED, **settings})
        play_tone(api)
        with check(f"{label}: auto sound is " + ("mono" if not settings else "stereo")):
            _, seen = packets(api, address)
            wrong = sum(mono != (not settings) for mono, loud in seen if loud or not settings)
            expect(wrong == 0, f"{wrong} of {len(seen)} packets are {'stereo' if not settings else 'mono'}")
        for mode in ("stereo", "mono"):
            with check(f"{label}: {mode} holds"):
                packets(api, address, channel_mode=mode)
    apply({**CENTRED, **QUIET_SOCKETS})
    # A chip in a socket goes on playing the tone of the case before, also without an address.
    ws.show_basic_screen(api)
    play_tone(api)
    with check(f"silent sockets at 0 dB: at least {QUIET_MONO_SHARE:.0%} of auto sound is mono"):
        _, seen = packets(api, address)
        mono = sum(mono for mono, _ in seen)
        expect(mono >= QUIET_MONO_SHARE * len(seen), f"{mono} of {len(seen)} packets mono")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    cli.add_device_arguments(parser)
    parser.add_argument("--receiver", default=None, help="address of this host as the device reaches it over Wi-Fi")
    args = parser.parse_args()
    api = UltimateApi(args.host, args.password or None, args.timeout)
    address = ws.receiver_address(api, args.receiver)
    original: dict = {}
    try:
        ws.require_wifi(api, address)
        if MIXER not in api.configs.category_names():
            suite_skip(SUITE, "the device has no audio mixer")
            return 0
        for category, item in {**CENTRED, **QUIET_SOCKETS}:
            original[category, item] = api.configs.current(category, item)
        ws.show_basic_screen(api)

        def apply(settings: dict) -> None:
            # What an earlier case changed goes back first.
            for (category, item), value in {**original, **settings}.items():
                api.configs.set(category, item, value)

        cases(api, address, apply)
    except ws.Unsupported as exc:
        suite_skip(SUITE, str(exc))
        return 0
    except (Failure, OSError) as exc:
        suite_fail(SUITE, format_exception(exc))
        return 1
    finally:
        for (category, item), value in original.items():
            teardown_step(f"restore {item}", lambda c=category, i=item, v=value: api.configs.set(c, i, v))
        teardown_step("silence the SID", lambda: api.machine.reset(force=True))
    suite_ok(SUITE)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
