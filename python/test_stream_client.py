"""Synthetic packet and localhost tests for the demo viewer."""
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import socket
import struct
import sys
import threading
import time
from types import SimpleNamespace
import unittest
from urllib.parse import parse_qs, parse_qsl, urlsplit

from stream_client import MULAW, Client, Handler, Stats, Video, audio_packet, mulaw, packbits


def packet(seq, frame, line, count, data, encoding=0):
    return struct.pack("<HHHHBBH", seq, frame, line, 384, count, 4, encoding) + data


class DecodeTests(unittest.TestCase):
    def test_video(self):
        v = Video()
        v.feed(packet(0, 0, 0, 1, b"\x21" * 192))
        _, frame = v.feed(packet(1, 0, 0x8000 | 239, 1, b"\x43" * 192))
        self.assertEqual(len(frame), 240 * 192)
        _, frame = v.feed(packet(3, 1, 0x8000 | 239, 1, bytes([161, 0x65]) * 2, 1))
        stats = Stats()
        for number in (65535, 0, 2, 1):
            stats.note(struct.pack("<H", number))
        self.assertEqual(stats.lost, 1)
        self.assertEqual(frame[:192], b"\x21" * 192)
        self.assertEqual(frame[-192:], b"\x65" * 192)
        _, frame = v.feed(packet(4, 2, 0x8001, 0, b"", 1))
        self.assertEqual(frame[-192:], b"\x65" * 192)
        _, frame = v.feed(packet(5, 3, 0x8000 | 271, 1, bytes(192)))
        self.assertEqual(len(frame), 272 * 192)
        self.assertEqual(v.feed(packet(0, 0, 239, 1, bytes(range(48)), 1)),
                         ("palette", bytes(range(48))))
        with self.assertRaises(ValueError):
            v.feed(b"\x00\x00")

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

    def test_packbits(self):
        self.assertEqual(packbits(b"\x02abc\xffd", 5), b"abcdd")
        for data in (b"\x80", b"\x02a", b"\xff"):
            with self.assertRaises(ValueError):
                packbits(data, 5)

    def test_audio(self):
        self.assertEqual([mulaw(x) for x in (0, 128, 255, 127, 254, 126)],
                         [-32124, 32124, 0, 0, 8, -8])
        for fmt in (0, 1, 4, 5):
            data = bytes([255]) * 192 if fmt & 1 else bytes(384)
            self.assertEqual(audio_packet(bytes([1, 0, fmt, 0]) + data, True),
                             struct.pack("<IB", 24000 if fmt & 4 else 48000, 1) + bytes(384))
        self.assertEqual(audio_packet(bytes(770), False), struct.pack("<IB", 48000, 2) + bytes(768))
        with self.assertRaises(ValueError):
            audio_packet(bytes(2), True)


    def test_decoders_agree_with_the_receiver_library_of_the_device_tests(self):
        sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tests" / "lib"))
        self.addCleanup(sys.path.pop, 0)
        import stream_receiver as sr
        self.assertEqual(b"".join(MULAW), struct.pack("<256h", *sr.mulaw_decode(bytes(range(256)))))
        for coded in (b"\x00\x11", b"\x7f" + bytes(range(128)), b"\x81\x22", b"\xff\x33",
                      b"\x02\x01\x02\x03\xfe\x44\x00\x55"):
            plain = sr.packbits_decode(coded)
            self.assertEqual(packbits(coded, len(plain)), plain)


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

    def test_each_stream_gets_its_own_encoding(self):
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
                                            video_encoding="raw", sample_rate=None, audio_encoding="mulaw"))
            for sock in client.sockets:
                self.addCleanup(sock.close)
            client.switch("wifi")
            client.stop()
        starts = {path: {k: v for k, v in query.items() if k != "ip"} for path, query in calls if ":start" in path}
        self.assertEqual(starts, {
            "/v1/streams/video:start_wifi": {"palette": "1", "frame_interval": "2", "encoding": "raw"},
            "/v1/streams/audio:start_wifi": {"encoding": "mulaw"}})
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
                    self.assertEqual(records[b"A"], struct.pack("<IB", 48000, 2) + bytes(768))
                finally:
                    client.closed = True
                    client.stop()
                    web.shutdown()
                    rest.shutdown()
            self.assertEqual(len(calls), 4)
            self.assertTrue(all(path.split("?")[0].endswith(":stop") for path, _ in calls[2:]))


if __name__ == "__main__":
    unittest.main()
