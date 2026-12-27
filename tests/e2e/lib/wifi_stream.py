"""What the Wi-Fi stream and screenshot suites share on the device side.

`stream_receiver.py` decodes packets and keeps statistics. This module starts
and stops the streams, finds out whether the device has the Wi-Fi block of the
gateware, puts a known picture on the C64, switches PAL and NTSC and checks the
pictures and tones that come back.

The calls, as the firmware's REST API describes them:

    PUT /v1/streams/<name>:start?ip=<host:port>[&palette=1]
    PUT /v1/streams/<name>:stop
    PUT /v1/streams/video:start_wifi?ip=<host:port>[&frame_interval=N][&palette=1]
    PUT /v1/streams/audio:start_wifi?ip=<host:port>[&channel_mode=auto|stereo|mono][&sample_rate=48000|24000]
    PUT /v1/streams/<name>:stop_wifi
    GET /v1/machine:screenshot[?format=raw]

`start` and `stop` are the wired stream. A Wi-Fi stream goes to one host, so these
suites send it unicast to this machine; a wired stream goes to a multicast group
on a port of its own, as the other stream suites do.
"""

from __future__ import annotations

import math
import random
import socket
import time
from collections import Counter
from collections.abc import Callable
from pathlib import Path

import assembler
import screenshot_decode as shot
import stream_receiver as sr
import uci as uci_lib
from api import UltimateApi
from report import Failure, detail, teardown_step

AV_DIRECTORY = Path(__file__).resolve().parent.parent / "av"
FIXTURE_SOURCE = AV_DIRECTORY / "wifi_fixture.asm"
LADDER_SOURCE = AV_DIRECTORY / "tone_ladder.asm"

SIGNATURE_ADDRESS = 0xC000
SIGNATURE = 0xA5
COUNTER_ADDRESS = 0xC001
MODE_ADDRESS = 0xC002
MODE_BARS, MODE_FLIP, MODE_NOISE = 0, 1, 2
FLIP_COLOURS = (2, 5)
FIXTURE_START_SECONDS = 10.0

# Text columns of the bars picture and where the first one starts in the 384
# pixel picture: a 320 pixel text area with a 32 pixel border on each side.
BARS_COLUMNS = 40
BARS_LEFT = 32
BARS_CELL = 8

STREAM_TIMEOUT_SECONDS = 20.0
LOSS_FLOOR = 3  # Packets a short radio disturbance can cost.
VIDEO_SOURCE_PORT = 53248
AUDIO_SOURCE_PORT = 54272

# The palette commands of the control target of the command interface.
CONFIG_CATEGORY = "C64 and Cartridge Settings"
CONFIG_COMMAND_INTERFACE = "Command Interface"
TARGET_CONTROL = 0x04
CTRL_GET_PALETTE, CTRL_SET_PALETTE, CTRL_SET_PALETTE_COLOR, CTRL_RESET_PALETTE = 0x51, 0x52, 0x53, 0x54
STATUS_OK = b"00,OK"
PALETTE_SECONDS = 4.0

SYSTEM_MODE = ("U64 Specific Settings", "System Mode")
VIC_HZ = {"PAL": 50.1245, "NTSC": 59.8261}
# What the audio rate follows: the VIC clock, so each standard has its own.
AUDIO_RATE_FULL = {"PAL": 47982.8869047619, "NTSC": 47940.3408482143}
# SID register values give a pitch proportional to the system clock.
CLOCK_HZ = {"PAL": 985248.0, "NTSC": 1022727.0}
LADDER_FREQUENCIES = (130.8, 146.8, 164.8, 174.6, 196.0, 220.0, 246.9, 261.6,
                      246.9, 220.0, 196.0, 174.6, 164.8, 146.8, 130.8)
LADDER_FRAMES_PER_NOTE = 10


class Unsupported(Exception):
    """The device cannot do what the suite asks; the suite reports a skip."""


def expect(condition: object, message: str) -> None:
    if not condition:
        raise Failure(message)


def repeat_once(measure: Callable[[Callable[[object, str], None]], None]) -> None:
    """`measure(limit)` takes a measurement and judges it. A limit that a pause of the radio can break goes
    through `limit`, a wrong sample or picture raises at once. When a limit fails, the measurement is taken
    once more, and the check fails when a limit fails again."""
    for last in (False, True):
        broken: list[str] = []
        measure(lambda condition, message, broken=broken: None if condition else broken.append(message))
        if not broken:
            return
        if last:
            raise Failure("; ".join(broken))
        detail(f"measured once more after: {'; '.join(broken)}")


# --------------------------------------------------------- stops and restores --


_NOT_RESTORED: list[str] = []


def restore_step(label: str, action: Callable[[], object]) -> bool:
    """`teardown_step` whose failure fails the suite, through `not_restored`."""
    done = teardown_step(label, action)
    if not done:
        _NOT_RESTORED.append(label)
    return done


def not_restored() -> list[str]:
    """The stops and restores that failed since the last call."""
    failed = list(_NOT_RESTORED)
    _NOT_RESTORED.clear()
    return failed


def close_suite(suite: str, report: tuple, failure: str = "", skipped: str = "") -> int:
    """The closing line of a suite and its exit code. `report` is (suite_ok, suite_fail, suite_skip).
    A stop or restore that failed fails the suite, whatever the checks said."""
    suite_ok, suite_fail, suite_skip = report
    failed = not_restored()
    if failed:
        failure = "; ".join(filter(None, (failure, "not restored: " + ", ".join(failed))))
    if failure:
        suite_fail(suite, failure)
        return 1
    if skipped:
        suite_skip(suite, skipped)
    else:
        suite_ok(suite)
    return 0


# --------------------------------------------------------------- addressing --


def local_address(towards: str) -> str:
    """This host's address on the route to `towards`."""
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        sock.connect((towards, 9))
        return sock.getsockname()[0]


def receiver_address(api: UltimateApi, override: str | None = None) -> str:
    """The address the device sends Wi-Fi streams to: this host, as the device sees it."""
    if override:
        return override
    return local_address(api.target.video_host)


# ------------------------------------------------------------- start / stop --


def call_stream(api: UltimateApi, stream: str, command: str, **params: object) -> tuple[int, str]:
    """PUT streams:<command> without raising on an HTTP error: the answer and its text."""
    code, _, body = api.rest.request("PUT", f"/v1/streams/{stream}:{command}", params=params or None,
                                     timeout=STREAM_TIMEOUT_SECONDS)
    return code, body.decode("utf-8", "replace")


def start_wifi(api: UltimateApi, stream: str, address: str, probe: bool = False,
               **params: object) -> None:
    """Start a Wi-Fi stream.

    The first start of a run is the `probe`. Its answer says whether Wi-Fi streaming can be
    tested here: 501 is a device without the Wi-Fi block of the gateware, 503 a Wi-Fi link
    that is down or has no address, and 404 without an error text firmware without the call.
    Each is Unsupported, with the reason. The same answers to a later start are failures,
    because the probe has shown that the device can do it.
    """
    code, text = call_stream(api, stream, "start_wifi", ip=address, **params)
    reason = ' '.join(text.split())
    if probe and code == 501:
        raise Unsupported(f"the device has no Wi-Fi stream block (HTTP 501: {reason[:80]})")
    if probe and code == 503 and "wifi link is down or has no ip address" in reason.lower():
        raise Unsupported(f"the Wi-Fi link is down or has no address (HTTP 503: {reason[:80]}), "
                          f"so no Wi-Fi stream can be tested")
    if probe and code == 404 and '"errors"' not in text:
        raise Unsupported(f"the firmware has no {stream}:start_wifi (HTTP 404)")
    if code != 200:
        raise Failure(f"{stream}:start_wifi answered HTTP {code}: "
                      f"{' '.join(text.split())[:160]}")


def stop_stream(api: UltimateApi, stream: str, wifi: bool = True) -> None:
    command = "stop_wifi" if wifi else "stop"
    code, text = call_stream(api, stream, command)
    if code != 200:
        raise Failure(f"{stream}:{command} answered HTTP {code}: {' '.join(text.split())[:160]}")


class Run:
    """Streams started and read for one measurement, stopped on leaving.

    `video()` and `audio()` start a stream and return its receiver. A Wi-Fi stream
    goes unicast to `address`; a wired one goes to `group` on a port of the
    receiver's own. Every stream started here is stopped on exit, audio first.
    """

    def __init__(self, api: UltimateApi, address: str, group: str | None = None) -> None:
        self.api = api
        self.address = address
        self.group = group or api.target.video_group
        self._started: list[tuple[str, bool]] = []
        self._sockets: list[sr.UdpReceiver] = []
        self.receivers: dict[str, object] = {}

    def _open(self, sink, name: str, wifi: bool) -> tuple[sr.UdpReceiver, str]:
        udp = sr.UdpReceiver(sink, group=None if wifi else self.group, name=name)
        self._sockets.append(udp)
        udp.start()
        return udp, f"{self.address if wifi else self.group}:{udp.port}"

    def video(self, wifi: bool = True, name: str | None = None, keep_frames: int = 16,
              **options: object) -> sr.VideoReceiver:
        name = name or ("wifi-video" if wifi else "wired-video")
        sink = sr.VideoReceiver(keep_frames=keep_frames)
        _, address = self._open(sink, name, wifi)
        self._start("video", address, wifi, options)
        self.receivers[name] = sink
        return sink

    def audio(self, wifi: bool = True, name: str | None = None, keep_samples: int = 0,
              late_after_s: float = 0.1, **options: object) -> sr.AudioReceiver:
        name = name or ("wifi-audio" if wifi else "wired-audio")
        sink = sr.AudioReceiver("wifi" if wifi else "wired", keep_samples, late_after_s)
        _, address = self._open(sink, name, wifi)
        self._start("audio", address, wifi, options)
        self.receivers[name] = sink
        return sink

    def _start(self, stream: str, address: str, wifi: bool, options: dict) -> None:
        # Before the call: a start whose answer is lost still gets its stop.
        if (stream, wifi) not in self._started:
            self._started.append((stream, wifi))
        if wifi:
            start_wifi(self.api, stream, address, **options)
        else:
            code, text = call_stream(self.api, stream, "start", ip=address, **options)
            if code != 200:
                raise Failure(f"{stream}:start answered HTTP {code}: {' '.join(text.split())[:160]}")

    def restart_video(self, wifi: bool, **options: object) -> None:
        """Start the video stream again to the receiver it already has."""
        name = "wifi-video" if wifi else "wired-video"
        port = next(udp.port for udp in self._sockets if udp.name == name)
        self._start("video", f"{self.address if wifi else self.group}:{port}", wifi, options)

    def close(self) -> None:
        for stream, wifi in sorted(self._started):  # audio first
            restore_step(f"stop {'Wi-Fi' if wifi else 'wired'} {stream}",
                         lambda s=stream, w=wifi: stop_stream(self.api, s, w))
        self._started.clear()
        for udp in self._sockets:
            udp.stop()
        self._sockets.clear()

    def __enter__(self) -> Run:
        return self

    def __exit__(self, *_exc) -> None:
        self.close()


def wait_until(condition: Callable[[], bool], timeout: float, what: str,
               interval: float = 0.05) -> None:
    deadline = time.monotonic() + timeout
    while not condition():
        if time.monotonic() >= deadline:
            raise Failure(f"{what} did not happen within {timeout:.1f}s")
        time.sleep(interval)


_SUPPORT: dict[str, str] = {}


def require_wifi(api: UltimateApi, address: str) -> None:
    """Raise Unsupported unless the device sends Wi-Fi audio packets.

    A 501, a link-down 503 or a 404 without an error text to the first `start_wifi` is a device that
    cannot be tested for Wi-Fi streaming, and the reason is given. A 200 with no packets
    at all is a failure: the call exists and the link or the block does not work.
    """
    key = api.host
    if key in _SUPPORT:
        if _SUPPORT[key]:
            raise Unsupported(_SUPPORT[key])
        return
    sink = sr.AudioReceiver("wifi")
    with sr.UdpReceiver(sink, name="probe") as udp:
        try:
            start_wifi(api, "audio", f"{address}:{udp.port}", probe=True)
        except Unsupported as exc:
            _SUPPORT[key] = str(exc)
            raise
        try:
            wait_until(lambda: sink.snapshot().datagrams > 0, 4.0, "a first Wi-Fi audio packet")
        except Failure:
            stop_stream(api, "audio")
            raise Failure("start_wifi was accepted and no packet arrived: is the Wi-Fi link "
                          "up and the receiver address reachable from the device?") from None
        finally:
            restore_step("stop the probe stream", lambda: stop_stream(api, "audio"))
    stats = sink.snapshot()
    if stats.malformed or stats.unknown_format:
        raise Failure(f"the Wi-Fi probe stream sent {stats.malformed} malformed packets and "
                      f"{stats.unknown_format} of an unknown format: {stats.errors}")
    _SUPPORT[key] = ""


# ---------------------------------------------------------- video standards --


def current_standard(api: UltimateApi) -> str | None:
    """The System Mode as the device has it, such as "PAL" or "NTSC-50"; None where it cannot be read."""
    try:
        return str(api.configs.current(*SYSTEM_MODE))
    except Failure:
        return None


def set_standard(api: UltimateApi, name: str) -> None:
    api.configs.set(*SYSTEM_MODE, name)


def standards(api: UltimateApi, wanted: str) -> list[str]:
    """The video standards to run: the two when the device can switch, else its own."""
    current = current_standard(api)
    if current is None:
        raise Unsupported("the device has no System Mode setting to read the video standard from")
    if wanted in ("PAL", "NTSC"):
        return [wanted]
    values = [str(v) for v in api.configs.item(*SYSTEM_MODE).get("values", [])]
    return [name for name in ("PAL", "NTSC") if name in values] or [current]


def lines_of(standard: str) -> int:
    return sr.PAL_LINES if standard == "PAL" else sr.NTSC_LINES


# ------------------------------------------------------------ test pictures --


def load_fixture(api: UltimateApi, mode: int, seed: int = 1) -> None:
    """Reset, run wifi_fixture.asm and select its picture."""
    api.machine.reset(force=True)
    api.machine.writemem(SIGNATURE_ADDRESS, bytes(1))
    code, _, body = api.runners.upload("run_prg", assembler.assemble(FIXTURE_SOURCE))
    if code != 200:
        raise Failure(f"run_prg answered HTTP {code}: {body[:160]!r}")
    wait_until(lambda: api.machine.readmem(SIGNATURE_ADDRESS, 1)[0] == SIGNATURE,
               FIXTURE_START_SECONDS, "the picture program starting", interval=0.1)
    if mode == MODE_NOISE:
        rng = random.Random(seed)
        api.machine.writemem(0x2000, rng.randbytes(8000))
        api.machine.writemem(0x0C00, rng.randbytes(1000))
        api.machine.writemem(0xD800, rng.randbytes(1000))
    api.machine.writemem(MODE_ADDRESS, bytes([mode]))
    counter = api.machine.readmem(COUNTER_ADDRESS, 1)[0]
    wait_until(lambda: api.machine.readmem(COUNTER_ADDRESS, 1)[0] != counter, 2.0,
               "the picture program counting frames")
    time.sleep(0.2)  # a frame of the new mode has been drawn


def show_basic_screen(api: UltimateApi) -> None:
    """Reset and wait for the start screen of BASIC."""
    api.machine.reset(force=True)
    ready = bytes((18, 5, 1, 4, 25, 46))  # READY. in screen codes
    wait_until(lambda: ready in api.machine.readmem(0x0400, 1000), FIXTURE_START_SECONDS,
               "READY on the BASIC screen", interval=0.1)


def show_text_at_bottom(api: UltimateApi, rows: int, seed: int = 5) -> None:
    """The BASIC screen with nothing but `rows` full rows of letters, the last ones of the screen.
    Detail at the bottom leaves the least time between the last packets of a frame and the next frame."""
    show_basic_screen(api)
    rng = random.Random(seed)
    letters = bytes(rng.randrange(1, 27) for _ in range(40 * rows))
    api.machine.writemem(0x0400, b" " * (1000 - len(letters)) + letters)


def bars_errors(indices: bytes, height: int) -> list[str]:
    """What differs from the colour bars picture; empty when it is that picture.

    Column c of the text area has colour c AND 15 on every row, and the border is
    black. Only the middle of the text area is sampled, so that the answer does not
    depend on how the picture is cropped above and below it.
    """
    if len(indices) != height * sr.PIXELS_PER_LINE:
        return [f"{len(indices)} pixels for {height} lines"]
    errors = []
    for y in range(height // 2 - 40, height // 2 + 41, 8):
        row = indices[y * sr.PIXELS_PER_LINE:(y + 1) * sr.PIXELS_PER_LINE]
        if row[4] != 0 or row[sr.PIXELS_PER_LINE - 5] != 0:
            errors.append(f"line {y}: border is {row[4]} and {row[sr.PIXELS_PER_LINE - 5]}, not 0")
        for column in range(BARS_COLUMNS):
            start = BARS_LEFT + column * BARS_CELL
            cell = row[start:start + BARS_CELL]
            if cell != bytes([column & 15]) * BARS_CELL:
                errors.append(f"line {y} column {column}: {cell.hex()} not colour {column & 15}")
    return errors[:5]


def flip_colour(indices: bytes) -> int:
    """The one colour of a flip picture; Failure when it is two frames in one."""
    colours = Counter(indices)
    if len(colours) != 1:
        raise Failure(f"a flip picture holds {len(colours)} colours, {dict(colours.most_common(4))}: "
                      f"a torn picture")
    colour = next(iter(colours))
    if colour not in FLIP_COLOURS:
        raise Failure(f"a flip picture has colour {colour}, expected one of {FLIP_COLOURS}")
    return colour


class FrameLog:
    """Every complete frame of a receiver, as its `on_frame`. A Wi-Fi picture takes too long to decode
    while packets arrive, so `decoded()` does it after the recording."""

    def __init__(self) -> None:
        self.frames: list[sr.Frame] = []

    def __call__(self, frame: sr.Frame) -> None:
        self.frames.append(frame)

    def decoded(self) -> list[sr.Frame]:
        frames = list(self.frames)
        sr.decode_frames(frames)
        return frames


class DominantColours(FrameLog):
    """The most common colour of every frame, for pictures that change."""

    @property
    def colours(self) -> Counter:
        found: Counter = Counter()
        for frame in self.decoded():
            value = Counter(frame.packed).most_common(1)[0][0]
            if value >> 4 == value & 15:
                found[value & 15] += 1
        return found


# ----------------------------------------------------------------- palettes --


def uci_palette(uci: uci_lib.Uci, command: int, payload: bytes = b"") -> bytes:
    transaction = uci.transact(bytes([TARGET_CONTROL, command]) + payload)
    if transaction.status_text != STATUS_OK:
        raise Failure(f"control command {command:#04x} answered {transaction.status_text!r}")
    return transaction.data


def triples(rgb: bytes) -> tuple[tuple[int, int, int], ...]:
    return tuple((rgb[i], rgb[i + 1], rgb[i + 2]) for i in range(0, 48, 3))


def flat(colours) -> bytes:
    return bytes(value for colour in colours for value in colour)


def await_palette(label: str, receivers: dict[str, sr.VideoReceiver], previous: int,
                  wanted: tuple) -> dict[str, sr.PalettePacket]:
    """Wait until every receiver announces `wanted` with a generation after `previous`."""
    def arrived() -> bool:
        return all(r.latest_palette is not None and r.latest_palette.colours == wanted
                   and r.latest_palette.generation != previous for r in receivers.values())
    try:
        wait_until(arrived, PALETTE_SECONDS, f"{label} on every receiver")
    except Failure as exc:
        got = {name: (r.latest_palette.generation, r.latest_palette.colours[:2])
               if r.latest_palette else None for name, r in receivers.items()}
        raise Failure(f"{exc}; latest {got}") from None
    return {name: r.latest_palette for name, r in receivers.items()}


# ----------------------------------------------------------------- the tones --


def play_noise(write: Callable[[int, bytes], object]) -> None:
    """SID noise, whose samples do not repeat, so that a stretch of them is found in one place only."""
    write(0xD400, bytes((0x00, 0xFF, 0x00, 0x08, 0x80, 0x00, 0xF0)))
    write(0xD404, bytes((0x81,)))
    write(0xD418, bytes((0x0F,)))


def goertzel(samples, rate: float, frequency: float) -> float:
    coefficient = 2.0 * math.cos(2.0 * math.pi * frequency / rate)
    previous = previous2 = 0.0
    for sample in samples:
        current = sample + coefficient * previous - previous2
        previous2 = previous
        previous = current
    return previous2 * previous2 + previous * previous - coefficient * previous * previous2


def tone_share(samples, rate: float, frequency: float) -> float:
    """How much of the sound is a tone of `frequency`: 1 for a pure one, however quiet, and little for a click."""
    mean = sum(samples) / len(samples)
    centred = [sample - mean for sample in samples]
    energy = sum(sample * sample for sample in centred)
    return goertzel(centred, rate, frequency) / (energy * len(centred) / 2) if energy else 0.0


def check_ladder(samples, rate: float, standard: str) -> str:
    """Raise unless the 15 notes of tone_ladder.asm are in `samples` at `rate`.

    The pitch scales with the system clock, so the NTSC notes sit 3.8% above the
    PAL ones; each slot is ten frames. The ladder is located by its
    highest note, the only one that is played once and far from the click of the volume
    register. That click can be louder than the notes, so the purest tone marks the note,
    not the loudest sound. Every note is then checked at that offset.
    """
    ratio = CLOCK_HZ[standard] / CLOCK_HZ["PAL"]
    expected = [f * ratio for f in LADDER_FREQUENCIES]
    slot = round(rate * LADDER_FRAMES_PER_NOTE / VIC_HZ[standard])
    window = round(rate * 0.10)
    latest = len(samples) - len(expected) * slot
    if latest < 0:
        raise Failure(f"{len(samples)} samples are shorter than the ladder of {len(expected) * slot}")
    centre = (slot - window) // 2
    step = max(1, window // 16)
    highest = expected.index(max(expected))
    shares = [(tone_share(samples[at + centre:at + centre + window], rate, expected[highest]), at)
              for at in range(highest * slot, latest + highest * slot + 1, step)]
    purest = max(shares)[0]
    pure = [at for share, at in shares if share >= 0.9 * purest]
    anchor = min(max((pure[0] + pure[-1]) // 2 - highest * slot, 0), latest)
    detected = []
    for index, wanted in enumerate(expected):
        at = anchor + index * slot + centre
        chunk = samples[at:at + window]
        best = max(sorted(set(expected)), key=lambda f: goertzel(chunk, rate, f))
        detected.append(best)
        if abs(best - wanted) > 0.5:
            raise Failure(f"ladder note {index}: expected {wanted:.1f} Hz, detected {best:.1f} Hz")
    return f"15 notes from {expected[0]:.1f} to {max(expected):.1f} Hz at {rate:.0f} Hz"


def audio_rate(standard: str, half: bool) -> float:
    return AUDIO_RATE_FULL[standard] / (2 if half else 1)


def block_rate(standard: str) -> float:
    """Blocks of Wi-Fi sound a second, at either sample rate: one packet or two each."""
    return AUDIO_RATE_FULL[standard] / sr.SOUND_PAIRS


CHANNEL_MODES = ("auto", "stereo", "mono")
# The sound settings, other than the defaults, that the long runs take through a phase each.
LONG_RUN_SOUND = tuple({"channel_mode": mode, "sample_rate": rate}
                       for mode, rate in (("stereo", 48000), ("stereo", 24000), ("mono", 24000)))
SAMPLE_RATES = (48000, 24000)


def sound_options() -> list[tuple[str, dict]]:
    """A label and the start options for each channel mode at each sample rate, the defaults first."""
    return [(f"{mode} at {rate // 1000} kHz", {} if (mode, rate) == ("auto", 48000)
             else {"channel_mode": mode, "sample_rate": rate})
            for rate in SAMPLE_RATES for mode in CHANNEL_MODES]


def format_faults(stats: sr.AudioStats, options: dict) -> str | None:
    """What in the format bytes of a Wi-Fi sound stream does not match its start options."""
    mode, rate = options.get("channel_mode", "auto"), options.get("sample_rate", 48000)
    wrong = [flags for flags in stats.formats
             if flags >> 4 or bool(flags & sr.SOUND_HALF_RATE) != (rate == 24000)
             or (mode != "auto" and bool(flags & sr.SOUND_MONO) != (mode == "mono"))]
    if wrong:
        counts = {f"{flags:#04x}": stats.formats[flags] for flags in wrong}
        return f"format bytes {counts} in a stream started as {mode} at {rate}"
    return None


# -------------------------------------------------------------- screenshots --

SCREENSHOT_PATH = "/v1/machine:screenshot"
SCREENSHOT_TIMEOUT_SECONDS = 30.0


def fetch_screenshot(api: UltimateApi, raw: bool) -> bytes:
    """One screenshot; 404 and 501 are a device without the call or without the Wi-Fi block."""
    code, _, body = api.rest.request("GET", SCREENSHOT_PATH, params={"format": "raw"} if raw else None,
                                     timeout=SCREENSHOT_TIMEOUT_SECONDS)
    if code in (404, 501):
        raise Unsupported(f"the device cannot take a screenshot (HTTP {code}: {body[:80]!r})")
    if code != 200:
        raise Failure(f"GET {SCREENSHOT_PATH}{'?format=raw' if raw else ''} answered HTTP {code}: "
                      f"{body[:120]!r}")
    return body


def decode_screenshot(body: bytes, raw: bool, lines: int) -> bytes:
    """Colour indices of a screenshot of `lines` lines, or Failure."""
    if raw:
        height, indices = shot.parse_raw(body)
    else:
        bitmap = shot.parse_png(body)
        height, indices = bitmap.height, bitmap.indices
    if height != lines:
        raise Failure(f"a screenshot of {height} lines in a {lines} line picture")
    return indices
