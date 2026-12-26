"""Synthetic packet and localhost tests for the demo viewer."""
import contextlib
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import math
import random
from pathlib import Path
import shutil
import socket
import struct
import subprocess
import sys
import threading
import time
from types import SimpleNamespace
import unittest
from unittest import mock
from urllib.parse import parse_qs, parse_qsl, urlsplit

from stream_client import (PAGE, PICTURE_DECODER_JS, SOUND_JS, Audio, Client, Handler, Stats, Video,
                           sound_packet)

# The encoders and the receiver library of the device tests.
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tests" / "lib"))
import stream_encoder as se  # noqa: E402
import stream_receiver as sr  # noqa: E402

NODE = shutil.which("node")


def packet(seq, frame, line, count, data, encoding=0):
    return struct.pack("<HHHHBBH", seq, frame, line, 384, count, 4, encoding) + data


def fields(record):
    """Rate, mono, missing pairs and the pairs of a sound record."""
    rate, mono, missing = struct.unpack_from("<IBI", record)
    pcm = struct.unpack("<{}h".format((len(record) - 9) // 2), record[9:])
    return rate, mono, missing, list(zip(pcm[::2], pcm[1::2]))


def node(script):
    return json.loads(subprocess.run([NODE, "-"], input=script, capture_output=True, text=True, check=True,
                                     timeout=60).stdout)


class DecodeTests(unittest.TestCase):
    def test_video(self):
        v = Video()
        v.feed(packet(0, 0, 0, 1, b"\x21" * 192))
        _, frame = v.feed(packet(1, 0, 0x8000 | 239, 1, b"\x43" * 192))
        self.assertEqual(len(frame), 240 * 192)
        _, frame = v.feed(packet(3, 1, 0x8000 | 239, 1, b"\x65" * 192))
        stats = Stats()
        for number in (65535, 0, 2, 1):
            stats.note(struct.pack("<H", number))
        self.assertEqual(stats.lost, 1)
        self.assertEqual(frame[:192], b"\x21" * 192)
        self.assertEqual(frame[-192:], b"\x65" * 192)
        _, frame = v.feed(packet(5, 3, 0x8000 | 271, 1, bytes(192)))
        self.assertEqual(len(frame), 272 * 192)
        self.assertEqual(v.feed(packet(0, 0, 239, 1, bytes(range(48)), 1)),
                         ("palette", bytes(range(48))))
        for bad in (b"\x00\x00", packet(6, 4, 0, 1, bytes(192), 1), packet(6, 4, 0, 0, bytes(99), 2),
                    packet(6, 4, 0x8000, 137, bytes(99), 2)):
            with self.assertRaises(ValueError):
                v.feed(bad)

    def test_packet_numbers(self):
        for numbers, lost in (((39990, 39991, 0, 1, 2), 0), ((10, 14), 3), ((65535, 0, 1), 0), ((5, 7, 6, 8), 1)):
            stats = Stats()
            for number in numbers:
                stats.note(struct.pack("<H", number))
            self.assertEqual(stats.lost, lost, numbers)

    def test_coded_pictures_are_reassembled(self):
        code = bytes(range(256)) * 14
        packets = se.picture_packets(code, 7)
        self.assertEqual(len(packets), 3)
        record = struct.pack("<H", 272) + code
        for order in ((0, 1, 2), (2, 0, 1)):
            v = Video()
            got = [v.feed(packets[i]) for i in order]
            self.assertEqual(got, [("code", None), ("code", None), ("code", record)], order)
        v = Video()
        for index in (0, 2):
            self.assertEqual(v.feed(packets[index]), ("code", None), "a picture without a packet was passed on")
        early, = se.picture_packets(b"abcd", 8, 3, 100)
        self.assertEqual(v.feed(early), ("code", struct.pack("<H", 100) + b"abcd"))
        self.assertEqual(v.feed(early), ("code", None))

    def test_malformed_packets_are_refused(self):
        def header(line, count, width=384, bpp=4, encoding=0, size=192):
            return struct.pack("<HHHHBBH", 0, 1, line, width, count, bpp, encoding) + bytes(size)

        for label, bad in (
                ("no code", header(0x8000, 100, encoding=2, size=0)),
                ("more code than a packet holds", header(0x8000, 100, encoding=2, size=1441)),
                ("another number of bits", header(0, 1, bpp=8)),
                ("a palette of another width", header(239, 1, width=320, encoding=1, size=48)),
                ("a palette of another line count", header(239, 2, encoding=1, size=48)),
                ("a palette of another depth", header(239, 1, bpp=8, encoding=1, size=48)),
                ("uncoded with the size of a palette", header(239, 1, size=48)),
                ("coded with the size of a palette", header(239, 1, encoding=2, size=48))):
            with self.subTest(label), self.assertRaises(ValueError):
                Video().feed(bad)
        data, = se.encode_block([(0, 0)] * 384, "mono")[0]
        loud, = se.encode_block([(40000, 40000)] * 384, "mono")[0]
        for label, bad in (("mono with a second prediction", data[:2] + bytes([data[2] | 2]) + data[3:]),
                           ("a sample outside 16 bits", loud)):
            with self.subTest(label), self.assertRaises(ValueError):
                sound_packet(bad)
        with self.assertRaises(ValueError):
            Audio().feed(bytes(769), False)

    def test_wifi_sound_is_never_played_as_ethernet_sound(self):
        for seed in (599, 735, 839):        # quiet noise whose packet has the length of an Ethernet packet
            rnd = random.Random(seed)
            data, = se.encode_block([(rnd.randint(-52, 52), rnd.randint(-52, 52)) for _ in range(384)], "stereo")[0]
            self.assertEqual(len(data), 770)
            with self.assertRaises(ValueError):
                Audio().feed(data, False)
        rnd = random.Random(1)
        for level in (0, 1, 15, 300, 32767):
            for _ in range(200):
                pcm = struct.pack("<384h", *(rnd.randint(-level, level) for _ in range(384)))
                self.assertEqual(Audio().feed(bytes(2) + pcm, False)[9:], pcm)

    def test_a_lost_packet_of_one_picture_is_not_made_up_from_the_next(self):
        first, second = (se.picture_packets(bytes([value]) * 4000, frame, 3 * frame) for frame, value in
                         ((0, 1), (1, 2)))
        v = Video()
        for packets in (first[:2], second[:1] + second[2:]):
            for data in packets:
                self.assertEqual(v.feed(data), ("code", None))

    def test_restart(self):
        v = Video()
        self.assertIsNotNone(v.feed(packet(0, 5000, 0x8000 | 239, 1, bytes(192)))[1])
        self.assertEqual(v.feed(packet(1, 4995, 0x8000 | 239, 1, bytes(192))), (None, None))
        _, frame = v.feed(packet(2, 0, 0x8000 | 239, 1, b"\x11" * 192))
        self.assertEqual(frame[-192:], b"\x11" * 192)
        stats = Stats()
        for number in (5000, 4999, 5001, 0, 1, 3):
            stats.note(struct.pack("<H", number))
        self.assertEqual((stats.lost, stats.last), (1, 3))

    def test_sound_agrees_with_the_receiver_library_of_the_device_tests(self):
        for source, mode, half in se.SOUNDS.values():
            for data in se.encode_sound(source(), mode, half=half):
                first, pairs, mono = sr.decode_sound(data)
                pcm = b"".join(struct.pack("<hh", *pair) for pair in pairs)
                self.assertEqual(sound_packet(data), (first, pcm, mono))
                for bad in (data[:-1], data + b"\0", data[:3] + b"\xc0" + data[4:]):
                    with self.assertRaises(ValueError):
                        sound_packet(bad)

    def test_sound_records(self):
        audio = Audio()
        rate, mono, missing, pairs = fields(audio.feed(bytes(2) + bytes(range(256)) * 3, False))
        self.assertEqual((rate, mono, missing, len(pairs)), (48000, 0, 0, 192))
        with self.assertRaises(ValueError):
            audio.feed(bytes(2), True)
        for half, mode in ((False, "auto"), (True, "stereo")):
            audio = Audio()
            first, = se.encode_sound(se.sound_mono()[:384], mode, half=half)
            rate, mono, missing, pairs = fields(audio.feed(first, True))
            self.assertEqual((rate, mono, missing, len(pairs)),
                             (24000, 0, 0, 192) if half else (48000, 1, 0, 384))
            self.assertEqual(audio.mono, not half)
            self.assertIsNone(audio.feed(first, True), "a repeated packet was played again")

    def test_gaps_of_1_3_and_15_packets(self):
        packets = se.encode_sound(se.sound_stereo() * 10, "stereo")
        divided = se.encode_sound(se.sound_divided() * 2, "stereo")
        self.assertEqual(len(divided), 4)
        for lost in (1, 3, 15):
            audio = Audio()
            audio.feed(packets[0], True)
            rate, _, missing, pairs = fields(audio.feed(packets[1 + lost], True))
            self.assertEqual((missing, len(pairs)), (lost * 384, 384), lost)
        cut = 2 * divided[1][3]
        for label, kept, expected in (("the second half of a block", (0, 2), (0, 384 - cut)),
                                      ("the first half", (0, 1, 3), (0, 0, cut))):
            audio = Audio()
            got = [fields(audio.feed(divided[i], True))[2] for i in kept]
            self.assertEqual(tuple(got), expected, label)
        # A restarted stream counts from 0 again and has no gap; a late packet is dropped.
        audio = Audio()
        later = struct.pack("<H", 5000) + packets[0][2:]
        audio.feed(later, True)
        self.assertEqual(fields(audio.feed(packets[0], True))[2], 0)
        audio.feed(packets[9], True)
        self.assertIsNone(audio.feed(packets[8], True))

    def test_block_numbers(self):
        packet = se.encode_sound([(0, 0)] * 384, "stereo")[0][2:]

        def missing(*numbers):
            audio = Audio()
            records = [audio.feed(struct.pack("<H", number & 0xFFFF) + packet, True) for number in numbers]
            return [None if r is None else fields(r)[2] // 384 for r in records][1:]

        for label, numbers, expected in (
                ("250 ahead is a gap", (1000, 1250), [125]),     # a gap is filled up to one second
                ("251 ahead starts afresh", (1000, 1251), [0]),
                ("16 behind is late", (1000, 984), [None]),
                ("17 behind starts afresh", (1000, 983, 984), [0, 0]),
                ("a restart late in a stream", (32769, 0, 1), [0, 0]),
                ("a restart at the end of the numbers", (65000, 0), [0])):
            self.assertEqual(missing(*numbers), expected, label)

    def test_lost_halves_of_divided_blocks_count(self):
        packets = se.encode_sound(se.sound_divided() * 4, "stereo")
        audio = Audio()
        for data in packets[0::2]:
            audio.feed(data, True)
        # The loss of the last second half shows only with the block after it.
        self.assertEqual(audio.lost, 3)
        v = SimpleNamespace(host="127.0.0.1", password=None, local_ip="127.0.0.1", interface="wifi",
                            no_audio=False, video_port=0, audio_port=0)
        client = Client(v)
        for sock in client.sockets:
            self.addCleanup(sock.close)
        audio_sock = next(sock for sock, kind in client.sockets.items() if kind == "audio")
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
            for data in packets[0::2]:
                sender.sendto(data, audio_sock.getsockname())
        for _ in range(20):
            client.receive()
        client.since -= 1
        client.receive()
        self.assertEqual(json.loads(client.report)[3][1], 3, "the page's count of lost sound")

    def test_the_help_says_which_sound_setting_is_closer(self):
        text = subprocess.run([sys.executable, str(Path(__file__).with_name("stream_client.py")), "--help"],
                              capture_output=True, text=True, check=True).stdout
        self.assertIn("--channel-mode {auto,stereo,mono}", text)
        self.assertIn("24000 with stereo is closer to the Ethernet sound than 48000 with mono",
                      " ".join(text.split()))

    def test_a_repeated_second_half_is_not_played_again(self):
        first, second = se.encode_sound(se.sound_divided(), "stereo")
        audio = Audio()
        audio.feed(first, True)
        audio.feed(second, True)
        self.assertIsNone(audio.feed(second, True))
        self.assertEqual(audio.lost, 0)

    def test_an_unknown_format_leaves_the_rate_and_is_reported_once(self):
        packets = se.encode_sound(se.sound_stereo() * 2, "stereo", half=True)
        audio = Audio()
        audio.feed(packets[0], True)
        with contextlib.redirect_stdout(io.StringIO()) as out:
            for number in (1, 2):
                record = audio.feed(struct.pack("<HB", number, 0x20) + bytes(9), True)
                rate, _, missing, pairs = fields(record)
                self.assertEqual((rate, missing, len(pairs)), (24000, 0, 192))
                self.assertIsNone(audio.mono, "the page would still name a mode")
        self.assertEqual(out.getvalue().count("Unknown sound format 2"), 1)

    def test_unknown_sound_format_is_silence(self):
        first, third = se.encode_sound(se.sound_stereo() * 2, "stereo")[0:3:2]
        audio = Audio()
        audio.feed(first, True)
        rate, _, missing, pairs = fields(audio.feed(struct.pack("<HB", 1, 0x20) + b"\xff" * 9, True))
        self.assertEqual((rate, missing, pairs), (48000, 0, [(0, 0)] * 384))
        self.assertEqual(fields(audio.feed(third, True))[2], 0)


class WifiRecordTests(unittest.TestCase):
    def test_coded_pictures_and_mono_sound_reach_the_page(self):
        client = Client(SimpleNamespace(host="127.0.0.1", password=None, local_ip="127.0.0.1", interface="wifi",
                                        no_audio=False, video_port=0, audio_port=0))
        for sock in client.sockets:
            self.addCleanup(sock.close)
        code = b"abcd"
        packets = {"video": se.picture_packets(code, 1)[0], "audio": silent_mono_packet()}
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
            for sock, kind in client.sockets.items():
                sender.sendto(packets[kind], sock.getsockname())
        deadline = time.monotonic() + 2
        while not client.pictures or not client.audio:
            self.assertLess(time.monotonic(), deadline)
            client.receive()
        with mock.patch("stream_client.time", mock.Mock(monotonic=lambda: client.since + 1)):
            client.receive()
        report = json.loads(client.report)
        self.assertEqual((report[1], report[4]), (1.0, "mono"))
        client.viewer = viewer = object()
        data, records = next(client.records(viewer)), {}
        while data:
            size, = struct.unpack_from("<I", data)
            records[data[4:5]], data = data[5:4 + size], data[4 + size:]
        self.assertEqual(records[b"C"], struct.pack("<H", 272) + code)
        self.assertNotIn(b"F", records)


def silent_mono_packet():
    data, = se.encode_sound([(0, 0)] * 384, "mono")
    return data


class DrawnTests(unittest.TestCase):
    def test_the_report_holds_the_pictures_the_page_drew(self):
        client = Client(SimpleNamespace(host="127.0.0.1", password=None, local_ip="127.0.0.1", interface="wifi",
                                        no_audio=True, video_port=0, audio_port=0))
        for sock in client.sockets:
            self.addCleanup(sock.close)
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            server.client = client
            threading.Thread(target=server.serve_forever, daemon=True).start()
            self.addCleanup(server.shutdown)
            connection = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=5)
            self.addCleanup(connection.close)
            for path, status in (("/drawn/30", 200), ("/drawn/12", 200), ("/drawn/x", 404)):
                connection.request("PUT", path)
                response = connection.getresponse()
                response.read()
                self.assertEqual(response.status, status, path)
            with mock.patch("stream_client.time", mock.Mock(monotonic=lambda: client.since + 2)):
                client.receive()
            report = json.loads(client.report)
        self.assertEqual(report[1], 0, "pictures received")
        self.assertEqual(report[5], 21)
        with mock.patch("stream_client.time", mock.Mock(monotonic=lambda: client.since + 2)):
            client.receive()
        self.assertEqual(json.loads(client.report)[5], 0, "pictures drawn since the last report")


# The page's picture and sound functions with a canvas, a decoder worker and an audio output that record.
HANDLE_JS = r"""
const posted = [], images = [], buffers = [], canvas = {height: 272}, stats = {}, sound = {};
const ctx = {createImageData: (w, h) => ({data: new Uint8Array(4 * w * h), height: h}),
  putImageData: im => images.push(im)};
const document = {querySelector: () => ({textContent: ''})};
class Worker { postMessage(message) { posted.push(message); } }
const Blob = class {}, URL = {createObjectURL: () => ''};
let tick; const requestAnimationFrame = f => tick = f, setInterval = () => 0, fetch = () => 0;
"""

PLAYED_JS = r"""
audio = {currentTime: 1, createBuffer(c, n) { const d = [new Float32Array(n), new Float32Array(n)];
    buffers.push(d); return {getChannelData: i => d[i]}; },
  createBufferSource() { return {connect() {}, start() {}}; }};
gain = {gain: {value: 1}};
"""


def page(script):
    """Runs `script` against the page's functions that draw, decode and play."""
    functions = (PAGE[PAGE.index("let palette="):PAGE.index("async function change")]
                 + PAGE[PAGE.index("function draw(f)"):PAGE.index("(async()=>")])
    return node(HANDLE_JS + SOUND_JS + functions + script)


# The page's play() with a clock and an audio output that records what it is given.
PLAY_JS = r"""
const played = [], clock = {currentTime: 0};
const audio = {get currentTime() { return clock.currentTime; },
  createBuffer(c, n, rate) { const d = [new Float32Array(n), new Float32Array(n)];
    return {duration: n / rate, getChannelData: i => d[i]}; },
  createBufferSource() { return {connect() {}, start(at, offset) {
    played.push({at, offset: offset || 0, duration: this.buffer.duration, now: clock.currentTime}); }}; }};
const gain = {gain: {value: 1}};
let next = 0, history = new Int16Array(0);
function run(lost, jitter) {
  next = 0; history = new Int16Array(0); played.length = 0;
  const delays = []; let missing = 0, dropped = 0;
  for (let b = 0; b < 400; b++) {
    if (b >= 100 && b < 100 + lost) { missing += 384; continue; }
    clock.currentTime = 1 + b * 0.008 + ((b * 7919) % 13) / 13 * jitter;
    const record = new Uint8Array(9 + 1536), view = new DataView(record.buffer);
    view.setUint32(0, 48000, true); view.setUint32(5, missing, true);
    const count = played.length;
    play(record);
    missing = 0;
    if (played.length === count) { dropped++; continue; }
    const p = played[count];
    // Delay from the arrival of a block to the end of its sound.
    delays[b] = p.at + p.duration - p.offset - 1 - b * 0.008;
    if (p.at < p.now - 1e-9) throw new Error('sound scheduled in the past');
  }
  return {before: delays[99], after: delays[100 + lost], last: delays[399], dropped};
}
console.log(JSON.stringify([0, 0.004].map(j => [1, 3, 8, 15, 30, 125].map(n => [n, j, run(n, j)]))));
"""


@unittest.skipUnless(NODE, "Node is not installed, so the page's JavaScript is not tested")
class PageTests(unittest.TestCase):
    def test_the_page_decodes_pictures_as_the_receiver_library_does(self):
        rng_picture = bytes((x * 7 ^ y * 3 ^ x * y >> 5) & 15 for y in range(272) for x in range(384))
        codes = [se.encode_picture(make()) for make in se.PICTURES.values()] + [se.encode_picture(rng_picture)]
        codes.append(codes[-1][:len(codes[-1]) // 2])
        script = PICTURE_DECODER_JS + """
        const crypto = require('crypto'), d = new PictureDecoder();
        console.log(JSON.stringify(%s.map(c => crypto.createHash('sha256')
          .update(d.decode(new Uint8Array(Buffer.from(c, 'hex')))).digest('hex'))));""" % json.dumps(
            [c.hex() for c in codes])
        expected = [hashlib.sha256(sr.decode_picture(code)[0]).hexdigest() for code in codes]
        self.assertEqual(node(script), expected)

    def test_the_delay_of_the_sound_stays_after_lost_packets(self):
        functions = SOUND_JS + PAGE[PAGE.index("function play(d)"):PAGE.index("function handle(k,d)")]
        for results in node(functions + PLAY_JS):
            for lost, jitter, result in results:
                label = "{} blocks lost, jitter {} ms: {}".format(lost, jitter * 1000, result)
                self.assertEqual(result["dropped"], 0, label)
                for key in ("after", "last"):
                    self.assertAlmostEqual(result[key], result["before"], delta=0.001, msg=label)

    def test_the_timing_of_a_gap(self):
        # next, now, gap and block in seconds: a gap shorter than the queue, a longer one of which a part has
        # passed, one that has passed altogether, and a queue that is too long.
        got = node(SOUND_JS + """console.log(JSON.stringify([[1.05, 1, .02, .008], [1.05, 1.08, .04, .008],
            [1.05, 2, .04, .008], [1.3, 1, .02, .008]].map(a => playTime(...a))));""")
        for result, expected in zip(got, ((1.05, 0, 1.078), (1.08, 0.03, 1.098), (2.06, 0.04, 2.068), None)):
            if expected is None:
                self.assertIsNone(result)
                continue
            for value, want in zip((result["at"], result["skip"], result["next"]), expected):
                self.assertAlmostEqual(value, want)

    def test_the_page_shows_the_lines_and_colours_it_is_given(self):
        got = page("""
        const palette_ = new Uint8Array(48); for (let i = 0; i < 16; i++) palette_[3 * i] = i;
        handle(80, palette_);
        handle(70, new Uint8Array(192 * 240).fill(0x21)); tick();
        const ethernet = [canvas.height, images[0].height, images[0].data[0], images[0].data[4]];
        // A picture that ended early is drawn over the top of the one before.
        worker.onmessage({data: {lines: 100, colours: new Uint8Array(384 * 272)}}); tick();
        const early = [canvas.height, images[1].height];
        // While the worker decodes, the newest three pictures wait for it.
        for (const value of [1, 2, 3, 4, 5]) handle(67, Uint8Array.from([16, 1, value]));
        const first = posted.map(m => [m.lines, ...m.code]);
        worker.onmessage({data: {lines: 272, colours: new Uint8Array(384 * 272)}});
        console.log(JSON.stringify([ethernet, early, first, posted.map(m => [m.lines, ...m.code])]));""")
        self.assertEqual(got, [[240, 240, 1, 2], [240, 100], [[272, 1]], [[272, 1], [272, 3]]])

    def test_the_page_shows_the_statistics(self):
        report = ["wifi", 50.1, [3.2, 1], [1.1, 2], "stereo", 49.9]
        got = page("handle(83, new TextEncoder().encode(%s)); console.log(JSON.stringify(stats.textContent));"
                   % json.dumps(json.dumps(report)))
        self.assertEqual(got, "wifi | 50.1 fps received, 49.9 drawn | Video 3.2 Mbit/s, 1 lost | "
                              "Audio 1.1 Mbit/s, 2 lost | stereo")

    def test_pictures_that_arrive_between_two_refreshes_are_all_drawn_and_a_slow_page_skips(self):
        got = page("""
        const shown = [], picture = value => ({data: {lines: 272, colours: new Uint8Array(384 * 272).fill(value)}});
        const palette_ = new Uint8Array(48); for (let i = 0; i < 16; i++) palette_[3 * i] = i;
        handle(80, palette_);
        function refresh() { const before = images.length; tick();
          shown.push(images.length > before ? images[images.length - 1].data[0] : null); }
        worker.onmessage(picture(1)); worker.onmessage(picture(2)); refresh(); refresh(); refresh();
        for (const value of [3, 4, 5, 6, 7]) worker.onmessage(picture(value));
        for (let i = 0; i < 4; i++) refresh();
        console.log(JSON.stringify(shown));""")
        self.assertEqual(got, [1, 2, None, 5, 6, 7, None])

    def test_the_page_fills_a_gap_with_the_sound_before_and_keeps_both_sides(self):
        got = page(PLAYED_JS + """
        function block(at, missing) {
          const record = new Uint8Array(9 + 1536), view = new DataView(record.buffer);
          view.setUint32(0, 48000, true); view.setUint32(5, missing, true);
          for (let i = 0; i < 384; i++) {
            const v = Math.round(8000 * Math.sin(2 * Math.PI * (at + i) / 109.4));
            view.setInt16(9 + 4 * i, v, true); view.setInt16(11 + 4 * i, v >> 1, true);
          }
          return record;
        }
        for (let b = 0; b < 20; b++) { audio.currentTime = 1 + b * 0.008; play(block(384 * b, 0)); }
        const before = buffers.length;
        audio.currentTime = 1 + 21 * 0.008;
        play(block(384 * 21, 384));
        if (buffers.length !== before + 1) throw new Error('the block after the gap was not played');
        const [left, right] = buffers[before];
        const gap = Array.from(left.subarray(0, 384));
        console.log(JSON.stringify([Math.max(...gap.map(Math.abs)) * 32768,
          Math.max(...gap.map((v, i) => Math.abs(right[i] - v / 2))) * 32768]));""")
        self.assertGreater(got[0], 6000, "the gap is silent")
        self.assertLess(got[1], 2, "the sides differ from what was sent")

    def test_a_history_too_short_to_search_leaves_the_gap_silent(self):
        got = node(SOUND_JS + """
        const r = fillGap(new Int16Array(1000).fill(5000), 100, new Int16Array(768).fill(7), 48000);
        console.log(JSON.stringify([Math.max(...r.gap), Math.min(...r.next), Math.max(...r.next)]));""")
        self.assertEqual(got, [0, 7, 7])

    def test_the_page_reports_the_pictures_it_draws(self):
        counter = PAGE[PAGE.index("let drawn=0;"):PAGE.index("async function change")]
        script = """const sent = [], draws = []; const frames = []; let tick, report;
        const requestAnimationFrame = f => tick = f, setInterval = f => report = f, draw = f => draws.push(f);
        const fetch = (path, options) => sent.push([path, options.method]);
        """ + counter + """
        for (const next of [1, 2, null, 3]) { if (next) frames.push(next); tick(); }
        report(); report();
        console.log(JSON.stringify(sent));"""
        self.assertEqual(node(script), [["/drawn/3", "PUT"], ["/drawn/0", "PUT"]])

    def test_gaps_of_1_3_and_15_packets_are_filled(self):
        tone = lambda n: int(8000 * math.sin(2 * math.pi * n / 109.4))
        step = 8000 * 2 * math.pi / 109.4
        for lost in (1, 3, 15):
            missing = 384 * lost
            history = [v for n in range(4800) for v in (tone(n), tone(n) // 2)]
            after = [v for n in range(4800 + missing, 4800 + missing + 384) for v in (tone(n), tone(n) // 2)]
            filled = node(SOUND_JS + """
            const r = fillGap(Int16Array.from(%s), %d, Int16Array.from(%s), 48000);
            console.log(JSON.stringify([Array.from(r.gap), Array.from(r.next)]));""" % (history, missing, after))
            gap, following = filled
            self.assertEqual((len(gap), len(following)), (2 * missing, len(after)), lost)
            self.assertEqual(following[2 * 96:], after[2 * 96:], "more than 2 ms after the gap changed")
            for side in (0, 1):
                joined = history[side::2] + gap[side::2] + following[side::2]
                jump = max(abs(b - a) for a, b in zip(joined, joined[1:]))
                self.assertLess(jump, 1.5 * step, "a jump with {} packets lost".format(lost))
            # The sound goes on at first, and has faded after 40 ms.
            self.assertGreater(max(map(abs, gap[:400])), 6000)
            if missing > 1920:
                self.assertEqual(set(gap[2 * 1920:]), {0})


def allowed(host, port, site=None):
    headers = {"Host": host, **({"Sec-Fetch-Site": site} if site else {})}
    handler = SimpleNamespace(headers=headers, server=SimpleNamespace(server_port=port),
                              send_error=lambda code: None)
    return Handler.allowed(handler)


class LocalTests(unittest.TestCase):
    def test_allowed(self):
        for host, port, site, expected in (
                ("127.0.0.1:8080", 8080, None, True), ("127.0.0.1:8080", 8080, "same-origin", True),
                ("127.0.0.1:8080", 8080, "none", True), ("127.0.0.1:8080", 8080, "cross-site", False),
                ("127.0.0.1:8080", 8080, "same-site", False), ("127.0.0.1", 8080, None, False),
                ("127.0.0.1", 80, None, True), ("127.0.0.1:80", 80, None, True),
                ("localhost", 80, None, False)):
            self.assertEqual(allowed(host, port, site), expected, (host, port, site))

    def test_failed_start_is_stopped(self):
        for refuse in (False, True):
            calls = []

            class REST(BaseHTTPRequestHandler):
                def do_PUT(self):
                    calls.append(self.path.split("?")[0])
                    if refuse and ":start" in self.path:
                        return self.send_error(403)
                    if not refuse and ":start" in self.path:
                        return  # Closes the connection without a reply.
                    self.send_response(200)
                    self.end_headers()

            with self.subTest(refuse=refuse), ThreadingHTTPServer(("127.0.0.1", 0), REST) as rest:
                threading.Thread(target=rest.serve_forever, daemon=True).start()
                self.addCleanup(rest.shutdown)
                client = Client(SimpleNamespace(host="127.0.0.1:" + str(rest.server_port), password=None,
                                                local_ip=None, interface="ethernet", no_audio=True,
                                                video_port=0, audio_port=0))
                for sock in client.sockets:
                    self.addCleanup(sock.close)
                with self.assertRaises(OSError):
                    client.switch("ethernet")
                # A refused start needs no stop; a start without a reply may have run.
                self.assertEqual("/v1/streams/video:stop" in calls, not refuse)
                self.assertFalse(client.started)

    def test_each_stream_gets_its_own_options(self):
        calls = []

        class REST(BaseHTTPRequestHandler):
            def do_PUT(self):
                url = urlsplit(self.path)
                calls.append((url.path, dict(parse_qsl(url.query))))
                self.send_response(200)
                self.end_headers()

        with ThreadingHTTPServer(("127.0.0.1", 0), REST) as rest:
            threading.Thread(target=rest.serve_forever, daemon=True).start()
            self.addCleanup(rest.shutdown)
            client = Client(SimpleNamespace(host="127.0.0.1:" + str(rest.server_port), password=None, local_ip=None,
                                            interface="wifi", no_audio=False, video_port=0, audio_port=0, frame_interval=2,
                                            channel_mode="mono", sample_rate=24000))
            for sock in client.sockets:
                self.addCleanup(sock.close)
            client.switch("wifi")
            client.stop()
        starts = {path: {k: v for k, v in query.items() if k != "ip"} for path, query in calls if ":start" in path}
        self.assertEqual(starts, {
            "/v1/streams/video:start_wifi": {"palette": "1", "frame_interval": "2"},
            "/v1/streams/audio:start_wifi": {"channel_mode": "mono", "sample_rate": "24000"}})
        self.assertEqual({path for path, _ in calls if ":stop" in path},
                         {"/v1/streams/video:stop_wifi", "/v1/streams/audio:stop_wifi"})

    def test_a_stream_of_another_receiver_is_left_alone(self):
        for stream, link, wanted, free in (("video", "ethernet", "ethernet", False), ("debug", "ethernet", "ethernet", False),
                                           ("video", "wifi", "wifi", False), ("video", "ethernet", "wifi", True),
                                           ("video", "wifi", "ethernet", True), ("audio", "wifi", "wifi", True)):
            calls = []

            class REST(BaseHTTPRequestHandler):
                def do_GET(self):
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(json.dumps({"errors": [], "streams": [
                        {"stream": stream, "interface": link, "ip": "192.0.2.9:11000"}]}).encode())

                def do_PUT(self):
                    calls.append(self.path)
                    self.send_response(200)
                    self.end_headers()

            with self.subTest(stream=stream, link=link, wanted=wanted), \
                    ThreadingHTTPServer(("127.0.0.1", 0), REST) as rest:
                threading.Thread(target=rest.serve_forever, daemon=True).start()
                self.addCleanup(rest.shutdown)
                client = Client(SimpleNamespace(host="127.0.0.1:" + str(rest.server_port), password=None, local_ip=None,
                                                interface=wanted, no_audio=True, video_port=0, audio_port=0,
                                                frame_interval=None))
                for sock in client.sockets:
                    self.addCleanup(sock.close)
                if free:
                    client.switch(wanted)
                    self.assertEqual(len(calls), 1)
                else:
                    with self.assertRaisesRegex(ValueError, "192.0.2.9:11000"):
                        client.switch(wanted)
                    self.assertEqual(calls, [])

    def test_an_invalid_packet_does_not_choose_the_sender(self):
        client = Client(SimpleNamespace(host="127.0.0.1", password=None, local_ip="127.0.0.1", interface="ethernet",
                                        no_audio=False, video_port=0, audio_port=0))
        for sock in client.sockets:
            self.addCleanup(sock.close)
        port = next(sock for sock, kind in client.sockets.items() if kind == "audio").getsockname()
        for source, data in (("127.0.0.2", bytes(900)), ("127.0.0.1", bytes(770))):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                sender.bind((source, 0))
                sender.sendto(data, port)
            client.receive()
        self.assertEqual(len(client.audio), 1)

    def test_a_second_sender_is_ignored(self):
        client = Client(SimpleNamespace(host="127.0.0.1", password=None, local_ip="127.0.0.1", interface="ethernet",
                                        no_audio=True, video_port=0, audio_port=0))
        sock, = client.sockets
        self.addCleanup(sock.close)
        for number, source in ((1, "127.0.0.1"), (2, "127.0.0.2"), (3, "127.0.0.1")):
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                sender.bind((source, 0))
                sender.sendto(packet(number, 1, 0, 4, bytes(768)), sock.getsockname())
            client.receive()
        self.assertEqual((client.stats["video"].last, client.stats["video"].lost), (3, 1))

    def test_stream(self):
        calls = []

        class REST(BaseHTTPRequestHandler):
            def do_PUT(self):
                calls.append((self.path, self.headers.get("X-Password")))
                self.send_response(200)
                self.end_headers()

        with ThreadingHTTPServer(("127.0.0.1", 0), REST) as rest:
            threading.Thread(target=rest.serve_forever, daemon=True).start()
            self.addCleanup(rest.shutdown)
            args = SimpleNamespace(host="127.0.0.1:" + str(rest.server_port), password="test",
                                   local_ip=None, interface="ethernet", no_audio=False,
                                   video_port=0, audio_port=0)
            client = Client(args)
            self.addCleanup(client.stop)
            for sock in client.sockets:
                self.addCleanup(sock.close)
            with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as web:
                web.client = client
                client.switch("ethernet")
                threading.Thread(target=web.serve_forever, daemon=True).start()
                try:
                    conn = http.client.HTTPConnection("127.0.0.1", web.server_port, timeout=3)
                    self.addCleanup(conn.close)
                    conn.request("GET", "/records")
                    response = conn.getresponse()
                    self.assertEqual(response.status, 200)
                    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
                        for path, password in calls:
                            self.assertEqual(password, "test")
                            query = parse_qs(urlsplit(path).query)
                            self.assertNotIn("interface", query)
                            host, port = query["ip"][0].split(":")
                            data = (packet(1, 1, 0x8000 | 239, 1, bytes(192))
                                    if "video" in path else bytes(770))
                            sender.sendto(data, (host, int(port)))
                    deadline = time.monotonic() + 2
                    while not client.pictures or client.stats["audio"].last is None:
                        self.assertLess(time.monotonic(), deadline)
                        client.receive()
                    records = {}
                    while not {b"F", b"A", b"P"} <= records.keys():
                        size, = struct.unpack("<I", response.read(4))
                        data = response.read(size)
                        records[data[:1]] = data[1:]
                    self.assertEqual(records[b"F"], bytes(240 * 192))
                    self.assertEqual(records[b"A"], struct.pack("<IBI", 48000, 0, 0) + bytes(768))
                finally:
                    client.closed = True
                    client.stop()
                    web.shutdown()
                    rest.shutdown()
            self.assertEqual(len(calls), 4)
            self.assertTrue(all(path.split("?")[0].endswith(":stop") for path, _ in calls[2:]))


if __name__ == "__main__":
    unittest.main()
