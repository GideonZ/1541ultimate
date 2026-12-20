"""Ultimate 64 stream viewer (Python 3.8+, no external packages)."""
import argparse
from collections import deque
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import ipaddress
import json
import os
from pathlib import Path
import select
import signal
import socket
import struct
import threading
import time
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import Request, build_opener, ProxyHandler
import webbrowser

PALETTE = bytes.fromhex("000000 efefef 8d2f34 6ad4cd 9835a4 4cb442 2c29b1 efef5d "
                        "984e20 5b3800 d1676d 4a4a4a 7b7b7b 9fef93 6d6aef b2b2b2")

# A packet this many numbers behind is a late duplicate; a larger step back is a restarted stream.
REORDER = 8

def packbits(data, size):
    out = bytearray()
    i = 0
    while i < len(data):
        count = data[i]
        i += 1
        length = count + 1 if count < 128 else 1
        if count == 128 or i + length > len(data):
            raise ValueError("Invalid PackBits run")
        out.extend(data[i:i + length] * (1 if count < 128 else 257 - count))
        i += length
        if len(out) > size:
            raise ValueError("Oversized PackBits packet")
    if len(out) != size:
        raise ValueError("Short PackBits packet")
    return out

def mulaw(value):
    value ^= 255
    magnitude = (((value & 15) * 8 + 132) << ((value >> 4) & 7)) - 132
    return -magnitude if value & 128 else magnitude

MULAW = [struct.pack("<h", mulaw(i)) for i in range(256)]

def audio_packet(data, wifi):
    if not wifi and len(data) == 770:
        return struct.pack("<IB", 48000, 2) + data[2:]
    if wifi and len(data) in (196, 388):
        fmt = data[2]
        if data[3] == 0 and not fmt & ~5 and len(data) == (196 if fmt & 1 else 388):
            pcm = b"".join(MULAW[b] for b in data[4:]) if fmt & 1 else data[4:]
            return struct.pack("<IB", 24000 if fmt & 4 else 48000, 1) + pcm
    raise ValueError("Invalid audio packet")

class Video:
    def __init__(self):
        self.pixels = bytearray(272 * 192)
        self.height = 272
        self.palette = PALETTE
        self.number = None
        self.ended = False
        self.extent = 0
    def feed(self, data):
        if len(data) < 12:
            raise ValueError("Short video packet")
        _, number, line, width, count, bpp, encoding = struct.unpack_from("<HHHHBBH", data)
        if width != 384 or bpp != 4 or encoding not in (0, 1):
            raise ValueError("Invalid video header")
        if len(data) == 60 and line == 239 and count == 1 and encoding == 1:
            self.palette = data[12:]
            return "palette", self.palette
        last, line = bool(line & 0x8000), line & 0x7fff
        end = line + count
        if end > 272 or (not count and (not last or len(data) != 12)):
            raise ValueError("Invalid video lines")
        body = packbits(data[12:], count * 192) if encoding else data[12:]
        if len(body) != count * 192:
            raise ValueError("Invalid video length")
        frame = None
        if number != self.number:
            if self.number is not None and (self.number - number) % 65536 <= REORDER:
                return None, None
            if self.number is not None and not self.ended:
                frame = self.picture()
            self.number, self.ended, self.extent = number, False, 0
        if not self.ended:
            # Each packet replaces only its own lines, preserving lost lines.
            self.pixels[line * 192:end * 192] = body
            self.extent = max(self.extent, end)
            if self.extent > 240 or (last and count and end == 240):
                self.height = 272 if self.extent > 240 else 240
            if last:
                self.ended, frame = True, self.picture()
        return "frame", frame
    def picture(self):
        return bytes(self.pixels[:self.height * 192])

class Stats:
    def __init__(self):
        self.last = None
        self.lost = self.octets = 0
    def note(self, data):
        number = int.from_bytes(data[:2], "little")
        step = 1 if self.last is None else (number - self.last) % 65536
        if step and 65536 - step > REORDER:
            if step < 32768:
                self.lost += step - 1
            self.last = number
        self.octets += len(data)

def api(args, path, method="GET", **params):
    url = "http://" + args.host + "/v1/" + path + "?" + urlencode(params)
    headers = {"X-Password": args.password} if args.password is not None else {}
    with build_opener(ProxyHandler({})).open(Request(url, headers=headers, method=method), timeout=5) as response:
        return response.read()

def screenshot(args, fmt="png"):
    try:
        return api(args, "machine:screenshot", format=fmt)
    except HTTPError as exc:
        if exc.code == 501:
            raise ValueError("Device lacks the Wi-Fi stream hardware block required for screenshots.")
        raise

def record(kind, data):
    return struct.pack("<I", 1 + len(data)) + kind + data

class Client:
    def __init__(self, args):
        self.args, self.lock = args, threading.Lock()
        self.ip = args.local_ip
        if self.ip is None:
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
                probe.connect((args.host.split(":")[0], 80))
                self.ip = probe.getsockname()[0]
        address = ipaddress.IPv4Address(self.ip)
        if address.is_multicast or address.is_unspecified or int(address) == 0xffffffff:
            raise ValueError("Local IP must be a single host address")
        self.sockets, self.started = {}, set()
        for kind in ("video", "audio"):
            if kind == "audio" and args.no_audio:
                continue
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            self.sockets[sock] = kind
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 20)
            sock.bind((self.ip, getattr(args, kind + "_port")))
            sock.setblocking(False)
        self.viewer = None
        self.closed = False
        self.reset(args.interface)
    def reset(self, interface):
        self.interface, self.video = interface, Video()
        self.stats = {kind: Stats() for kind in ("video", "audio")}
        self.senders = {}
        self.frame, self.audio = None, deque(maxlen=40)
        self.report, self.frames = b"", 0
        self.since = self.last_packet = time.monotonic()
        self.hinted = False
    def stop(self):
        for kind, interface in list(self.started):
            try:
                api(self.args, "streams/" + kind + (":stop_wifi" if interface == "wifi" else ":stop"), "PUT")
                self.started.remove((kind, interface))
            except (OSError, http.client.HTTPException) as exc:
                print("Stop failed:", exc)
    def switch(self, interface):
        with self.lock:
            if self.closed:
                raise ValueError("Viewer is shutting down")
            self.stop()
            if self.started:
                raise ValueError("Could not stop current streams")
            for sock in self.sockets:
                for _ in range(1024):
                    try:
                        sock.recv(65535)
                    except BlockingIOError:
                        break
            self.reset(interface)
            try:
                for sock, kind in self.sockets.items():
                    options = {"palette": 1} if kind == "video" else {}
                    if interface == "wifi":
                        for name in ("frame_interval",) if kind == "video" else ("sample_rate",):
                            options[name] = getattr(self.args, name)
                        options["encoding"] = getattr(self.args, kind + "_encoding")
                        options = {name: value for name, value in options.items() if value is not None}
                    # Recorded before the request so a lost reply still gets a stop.
                    self.started.add((kind, interface))
                    try:
                        api(self.args, "streams/" + kind + (":start_wifi" if interface == "wifi" else ":start"), "PUT",
                            ip="{}:{}".format(self.ip, sock.getsockname()[1]), **options)
                    except HTTPError:
                        self.started.discard((kind, interface))
                        raise
            except BaseException:
                self.stop()
                raise
    def receive(self):
        ready = select.select(list(self.sockets), [], [], 0.05)[0]
        with self.lock:
            for sock in ready:
                try:
                    data, (sender, _) = sock.recvfrom(65535)
                    kind = self.sockets[sock]
                    # The device sends from the address of the interface, which can differ from `host`,
                    # so a stream belongs to the first host that sent it.
                    if self.senders.setdefault(kind, sender) != sender:
                        continue
                    if kind == "video":
                        name, frame = self.video.feed(data)
                        if name == "palette":
                            continue
                        if frame is not None:
                            self.frame = frame
                            self.frames += 1
                    else:
                        self.audio.append(audio_packet(data, self.interface == "wifi"))
                    self.stats[kind].note(data)
                    self.last_packet = time.monotonic()
                except (ValueError, BlockingIOError):
                    pass
            now = time.monotonic()
            if not self.hinted and now - self.last_packet >= 3:
                print("No stream packets for 3 seconds. Check the firewall and selected interface.")
                self.hinted = True
            elapsed = now - self.since
            if elapsed >= 1:
                self.report = json.dumps([self.interface, round(self.frames / elapsed, 1),
                    *[(round(s.octets * 8 / elapsed / 1e6, 2), s.lost) for s in self.stats.values()]]).encode()
                self.frames, self.since = 0, now
                for s in self.stats.values():
                    s.octets = 0
    def records(self, viewer):
        previous = (None, None, None)
        while not self.closed:
            with self.lock:
                if self.viewer is not viewer:
                    return
                current = self.video.palette, self.frame, self.report
                items = [record(k, x) for k, x, old in zip((b"P", b"F", b"S"), current, previous)
                         if x and x is not old]
                items.extend(record(b"A", a) for a in self.audio)
                self.audio.clear()
                previous = current
            if items:
                yield b"".join(items)
            else:
                time.sleep(0.01)

class Handler(BaseHTTPRequestHandler):
    def respond(self, status, data, content="text/plain"):
        self.send_response(status)
        self.send_header("Content-Type", content)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)
    def allowed(self):
        host, port = self.headers.get("Host"), self.server.server_port
        # Browsers omit the default port from Host. Sec-Fetch-Site rejects other web pages.
        if (host == "127.0.0.1:{}".format(port) or port == 80 and host == "127.0.0.1") \
                and self.headers.get("Sec-Fetch-Site", "none") in ("same-origin", "none"):
            return True
        self.send_error(403)
        return False
    def do_PUT(self):
        if not self.allowed():
            return
        if self.path not in ("/wifi", "/ethernet"):
            return self.send_error(404)
        try:
            self.server.client.switch(self.path[1:])
            self.respond(200, b"OK")
        except (OSError, ValueError) as exc:
            self.respond(502, str(exc).encode())
    def do_GET(self):
        if not self.allowed():
            return
        client = self.server.client
        if self.path == "/":
            return self.respond(200, PAGE.encode(), "text/html; charset=utf-8")
        if self.path == "/screenshot.png":
            try:
                return self.respond(200, screenshot(client.args), "image/png")
            except (OSError, ValueError) as exc:
                return self.respond(502, str(exc).encode())
        if self.path != "/records":
            return self.send_error(404)
        self.connection.settimeout(2)
        self.connection.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 65536)
        with client.lock:
            if client.viewer is not None:
                try:
                    client.viewer.shutdown(socket.SHUT_RDWR)
                except OSError:
                    pass
            client.viewer = self.connection
            client.audio.clear()
        try:
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            for data in client.records(self.connection):
                self.wfile.write(data)
        except OSError:
            pass

# Records: little-endian uint32 length (including type), then P RGB, F packed
# pixels, A uint32 rate + uint8 channels + int16 PCM, or S JSON statistics.
PAGE = """<!doctype html><meta charset="utf-8"><title>Ultimate 64 streams</title>
<style>body{background:#202020;color:white;font:16px sans-serif;text-align:center}
canvas{image-rendering:pixelated;width:min(96vw,768px);height:auto}button{margin:6px}</style>
<h1>Ultimate 64</h1><button onclick="change('ethernet')">Ethernet</button>
<button onclick="change('wifi')">Wi-Fi</button><button onclick="shot()">Screenshot</button>
<button id="sound">Enable sound</button><p id="stats">Waiting for video</p><canvas width="384" height="272"></canvas>
<script>
const canvas=document.querySelector('canvas'), ctx=canvas.getContext('2d');
const stats=document.querySelector('#stats'), sound=document.querySelector('#sound');
let palette=new Uint8Array(48), audio, next=0, gain, frame;
function redraw(){if(frame){draw(frame);frame=null;}requestAnimationFrame(redraw);}
requestAnimationFrame(redraw);
async function change(i){let r=await fetch('/'+i,{method:'PUT'});if(!r.ok)alert(await r.text());}
async function shot(){let r=await fetch('/screenshot.png');if(!r.ok)return alert(await r.text());
 let a=document.createElement('a');a.href=URL.createObjectURL(await r.blob());a.download='screenshot.png';a.click();
 setTimeout(()=>URL.revokeObjectURL(a.href),1000);}
sound.onclick=async()=>{if(!audio){audio=new (window.AudioContext||window.webkitAudioContext)();
 gain=audio.createGain();gain.connect(audio.destination);gain.gain.value=0;}
 await audio.resume();gain.gain.value=1-gain.gain.value;sound.textContent=gain.gain.value?'Mute sound':'Enable sound';};
function draw(d){if(canvas.height!==d.length/192)canvas.height=d.length/192;
 let im=ctx.createImageData(384,canvas.height);
 for(let i=0,j=0;i<d.length*2;i++){let c=((d[i>>1]>>(4*(i&1)))&15)*3;
 im.data[j++]=palette[c];im.data[j++]=palette[c+1];im.data[j++]=palette[c+2];im.data[j++]=255;}
 ctx.putImageData(im,0,0);}
function handle(k,d){
 if(k===80)palette=d;
 if(k===70)frame=d;
 if(k===65&&audio&&gain.gain.value){let v=new DataView(d.buffer,d.byteOffset),rate=v.getUint32(0,true),ch=d[4];
 let now=audio.currentTime;if(next>now+0.18)return;if(next<now)next=now+0.06;
 let b=audio.createBuffer(ch,(d.length-5)/(2*ch),rate);
 for(let c=0;c<ch;c++){let a=b.getChannelData(c);for(let i=0;i<a.length;i++)a[i]=v.getInt16(5+2*(i*ch+c),true)/32768;}
 let s=audio.createBufferSource();s.buffer=b;s.connect(gain);s.start(next);next+=b.duration;}
 if(k===83){let [i,f,v,a]=JSON.parse(new TextDecoder().decode(d));
 stats.textContent=i+' | '+f+' fps | Video '+v[0]+' Mbit/s, '+v[1]+' lost | Audio '+a[0]+' Mbit/s, '+a[1]+' lost';}}
(async()=>{let reader=(await fetch('/records')).body.getReader(), pending=new Uint8Array(0);
 for(;;){let {value,done}=await reader.read();if(done)break;
 let d=new Uint8Array(pending.length+value.length);d.set(pending);d.set(value,pending.length);
 let v=new DataView(d.buffer),p=0;while(p+4<=d.length){let n=v.getUint32(p,true);if(p+4+n>d.length)break;
 handle(d[p+4],d.slice(p+5,p+4+n));p+=4+n;}pending=d.slice(p);}
 stats.textContent='Disconnected';})().catch(e=>stats.textContent='Disconnected: '+e);
</script>"""

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("host")
    p.add_argument("--interface", choices=("ethernet", "wifi"), default="ethernet")
    p.add_argument("--video-encoding", choices=("packbits", "raw"))
    p.add_argument("--audio-encoding", choices=("pcm", "mulaw"))
    p.add_argument("--frame-interval", type=int, choices=range(1, 256), metavar="N")
    p.add_argument("--sample-rate", type=int, choices=(24000, 48000))
    for kind, port in (("video", 11000), ("audio", 11001), ("http", 0)):
        p.add_argument("--" + kind + "-port", type=int, default=port)
    for flag in ("no-audio", "no-browser"):
        p.add_argument("--" + flag, action="store_true")
    for flag in ("local-ip", "screenshot"):
        p.add_argument("--" + flag)
    p.add_argument("--password", default=os.environ.get("U64_PASS"), help="default: the environment variable U64_PASS")
    args = p.parse_args()
    for name in ("SIGTERM", "SIGHUP", "SIGBREAK"):
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), signal.default_int_handler)
    try:
        if args.screenshot:
            path = Path(args.screenshot)
            if path.suffix.lower() not in (".png", ".raw"):
                p.error("Screenshot file must end in .png or .raw")
            path.write_bytes(screenshot(args, path.suffix.lower()[1:]))
            return
        client = Client(args)
        try:
            with ThreadingHTTPServer(("127.0.0.1", args.http_port), Handler) as server:
                server.client = client
                client.switch(args.interface)
                threading.Thread(target=server.serve_forever, daemon=True).start()
                url = "http://127.0.0.1:{}".format(server.server_port)
                print(url, flush=True)
                if not args.no_browser:
                    webbrowser.open(url)
                try:
                    while True:
                        client.receive()
                finally:
                    server.shutdown()
        finally:
            with client.lock:
                client.closed = True
                client.stop()
                for sock in client.sockets:
                    sock.close()
    except KeyboardInterrupt:
        pass
    except (OSError, ValueError) as exc:
        p.exit(1, str(exc) + "\n")

if __name__ == "__main__":
    main()
