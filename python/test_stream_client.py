"""Synthetic packet and localhost tests for the demo viewer."""
import hashlib
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import math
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
from urllib.parse import parse_qs, parse_qsl, urlsplit

from stream_client import (PICTURE_DECODER_JS, SOUND_JS, Audio, Client, Handler, Stats, Video,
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

    def test_unknown_sound_format_is_silence(self):
        first, third = se.encode_sound(se.sound_stereo() * 2, "stereo")[0:3:2]
        audio = Audio()
        audio.feed(first, True)
        rate, _, missing, pairs = fields(audio.feed(struct.pack("<HB", 1, 0x20) + b"\xff" * 9, True))
        self.assertEqual((rate, missing, pairs), (48000, 0, [(0, 0)] * 384))
        self.assertEqual(fields(audio.feed(third, True))[2], 0)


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
                    while client.frame is None or client.stats["audio"].last is None:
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
