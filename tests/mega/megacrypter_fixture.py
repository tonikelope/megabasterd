"""Independent MegaCrypter and MEGA data fixtures. No server credentials or external network."""
import base64
import email.utils
import time
import hashlib
import http.client
import http.server
import os
import json
import pathlib
import struct
import subprocess
import sys
import tempfile
import threading
from Crypto.Cipher import AES
from Crypto.Util.Padding import pad

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "transport"))
from process_budget import process_timeout
from loopback_http import LoopbackServer
from socks4_fixture import socks4_proxy


# The concurrent test waves can exceed Python 3.12's five-connection backlog.
if sys.platform == "darwin":
    LoopbackServer.request_queue_size = 128

b64 = lambda b: base64.b64encode(b).decode("ascii")
data = bytes(range(251)) * 38127 + b"odd"
key, nonce, salt, iv = bytes(range(16)), bytes(range(8)), bytes(range(16, 32)), bytes(range(32, 48))
secret = hashlib.pbkdf2_hmac("sha256", "test-ñ-key".encode(), salt, 1 << 14)

def field(raw, vector=iv):
    return b64(AES.new(secret, AES.MODE_CBC, vector).encrypt(pad(raw, 16)))

def file_key(raw):
    mac = bytes(16)
    pos = 0
    for i in range(1, 200):
        if pos >= len(raw):
            break
        chunk = raw[pos:pos + min(8, i)*131072]
        pos += len(chunk)
        part = AES.new(key, AES.MODE_CBC, nonce*2).encrypt(chunk + bytes(-len(chunk) % 16))[-16:]
        mac = AES.new(key, AES.MODE_CBC, mac).encrypt(part)
    a, b, c, d = struct.unpack(">4I", mac)
    right = nonce + struct.pack(">2I", a ^ b, c ^ d)
    return bytes(x ^ y for x, y in zip(right, key)) + right

fullkey = file_key(data)
replacement = data[::-1]
replacement_key = file_key(replacement)
replacement_cipher = AES.new(key, AES.MODE_CTR, nonce=nonce).encrypt(replacement)
cipher = AES.new(key, AES.MODE_CTR, nonce=nonce).encrypt(data)
large_key = file_key(data * 5)
large_cipher = AES.new(key, AES.MODE_CTR, nonce=nonce).encrypt(data * 5)
calls = {}
ranges = {}
large_files = {"large", "rotate", "scale", "shareda", "sharedb", "trickle"}
trickle_wave = threading.Barrier(3, timeout=6)
trickle_requests = []
single_slot_requests = []
tail_requests = []
parallel = threading.Barrier(6, timeout=8)
shared_ready = threading.Event()
shared_wave = threading.Barrier(4, timeout=8)
stalled = threading.Barrier(2, timeout=6)
tunnels = {}
quota_exits = []
range_lock = threading.Lock()
# Hold worker zero until worker one has requested another block through the spare route.
used_spare = threading.Event()

batch_info, batch_data = [], {}
batch_retry = {}
cooldown_attempts = []
clipped = threading.Event()
retried = []

class Server(http.server.BaseHTTPRequestHandler):
    probes = 0
    def do_HEAD(self):
        if self.path == "/reconnect":
            Server.probes += 1
            self.respond(b"", 503 if Server.probes == 1 else 204)
        else:
            self.respond(b"", 509)

    def log_message(self, *_):
        pass
    def respond(self, obj, code=200, headers=()):
        raw = json.dumps(obj).encode() if isinstance(obj, dict) else obj
        self.send_response(code)
        self.send_header("Content-Length", str(len(raw)))
        for key, value in headers:
            self.send_header(key, value)
        self.end_headers()
        # A zero-length 509 is complete at the end of the headers. The client
        # can already have closed the socket before a redundant send on Windows.
        if not raw:
            return
        try:
            self.wfile.write(raw)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass
    def do_POST(self):
        if "Proxy-Authorization" in self.headers or "Authorization" in self.headers:
            return self.send_error(403)
        assert self.path == "/api"
        req = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        kind = req["link"].split("!")[1].removesuffix("abcdefghijklmnop")
        locked = kind in ("protected", "coolrecover")
        if req["m"] == "info":
            if kind == "sharedb":
                assert shared_ready.wait(8)
            assert set(req) == {"m", "link"}
            if kind.startswith("batch"):
                batch_info.append(time.monotonic())
                if calls.get(kind):
                    batch_retry[kind] = batch_info[-1]
                if len(batch_info) == 1:
                    return self.respond(b"", 429, (("Retry-After", "1"),))
            if kind == "providerquota":
                return self.respond(b"", 509, (("Retry-After", "90"),))
            if kind == "busyapi":
                return self.respond(b"", 429, (("retry-after", "72"),))
            if kind == "missing":
                return self.respond({"error": 23})
            rawkey = file_key(b"") if kind == "empty" else fullkey
            if kind == "replaced" and calls.get(kind):
                rawkey = replacement_key
            if kind in large_files:
                rawkey = large_key
            encoded = base64.urlsafe_b64encode(rawkey).rstrip(b"=").decode()
            return self.respond({"name": field(b"file.bin") if locked else
                                 {"plain": "film.mkv.part2-2", "second": "film.mkv.part1-2",
                                  "other": "other.mp4"}.get(kind, "file.bin") if getattr(self.server, "stream_test", False) else "file.bin",
                                 "key": field(rawkey) if locked else encoded,
                                 "size": 0 if kind == "empty" else len(large_cipher) if kind in large_files else len(data), "expire": "123#opaque",
                                 "pass": "26#bad" if kind == "malformed" else
                                     "#".join(("14", field(secret), b64(salt), b64(iv))) if locked else False})
        assert req["m"] == "dl" and req["ssl"] and req["noexpire"] == "opaque"
        assert set(req) == {"m", "link", "ssl", "noexpire"}
        calls[kind] = calls.get(kind, 0) + 1
        path = "stale" if kind == "renew" and calls[kind] == 1 else kind
        url = origin + "/" + ("routed" if getattr(self.server, "stream_route", False) else path)
        if kind == "fourdomain":
            url = url.replace("127.0.0.1", "localhost")
        if kind == "badurl":
            url = "https://example.org/not-a-storage-server"
        self.respond({"url": field(url.encode(), salt) if locked else url,
                      "pass": b64(salt) if locked else False})
    def do_GET(self):
        if "Proxy-Authorization" in self.headers or "Authorization" in self.headers:
            return self.send_error(403)
        _, kind, part = self.path.split("/")
        if kind in ("routed", "rotate", "recover", "scale", "broken", "coolrecover") and self.headers.get("X-Test-Tunnel") != "1":
            return self.respond(b"", 403)
        if kind in ("quotaexit", "quotaagain"):
            quota_exits.append((kind, 0))
            return self.respond(b"", 509, (("X-MEGA-Time-Left", "120"),))
        if kind == "stale":
            return self.respond(b"", 403)
        if kind.startswith("batch"):
            if calls[kind] == 1:
                # The second transfer can hit quota after the first has already
                # resumed. Never rely on both wait intervals overlapping.
                if kind == "batchB":
                    time.sleep(1.2)
                with range_lock:
                    batch_data.setdefault(kind, time.monotonic())
                return self.respond(b"", 509, (("X-MEGA-Time-Left", "1"),))
        if kind == "wait":
            return self.respond(b"wait", 509, (("x-MeGa-Time-Left", "123"), ("Retry-After", "22")))
        if kind == "busy":
            return self.respond(b"wait", 429, (("X-MEGA-Time-Left", "2x"), ("Retry-After", "17")))
        if kind == "httpdate":
            date = email.utils.formatdate(time.time() + 180, usegmt=True)
            return self.respond(b"", 429, (("Retry-After", date),))
        if kind == "quota":
            return self.respond(b"", 509)
        start, _, end = part.partition("-")
        with range_lock:
            ranges.setdefault(kind, []).append(part)
            attempt = len(ranges[kind])
        if kind == "sparse" and start == "0" and end == "4718591" and calls[kind] == 1:
            wait_for_close(self)
            return
        if kind in ("shareda", "sharedb") and attempt <= 2:
            if kind == "shareda" and attempt == 2:
                shared_ready.set()
            # Neither file may finish a range until both have two live requests.
            shared_wave.wait()
        gate = getattr(self.server, "stream_gate", None)
        if gate and int(start) in range(4096, 4096 * 9, 4096):
            gate.wait()
        if kind == "parallel":
            parallel.wait()
        source = large_cipher if kind in large_files else cipher
        if kind == "replaced" and calls[kind] > 1:
            source = replacement_cipher
        block = source[int(start):int(end)+1 if end else len(source)]
        if kind == "localresume" and server.interrupt:
            if start == "0":
                self.send_response(206)
                self.send_header("Content-Length", str(len(block)))
                self.end_headers()
                self.wfile.write(block[:393216 + 127])
                self.wfile.flush()
            wait_for_close(self)
            return
        if kind == "queueclip":
            if calls[kind] > 1:
                retried.append(int(start))
            elif start == "0":
                # Hold all other slots until two chunks are committed, then
                # remove the tail of the second chunk behind the writer.
                self.send_response(200)
                self.send_header("Content-Length", str(len(block)))
                self.end_headers()
                self.wfile.write(block[:393216])
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    paths = list(stage.glob("*.mctemp/download"))
                    if len(paths) == 1 and paths[0].stat().st_size == 393216:
                        with paths[0].open("r+b") as output:
                            output.truncate(393216 - 123)
                        clipped.set()
                        try:
                            self.wfile.write(block[393216:])
                        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
                            pass  # Another slot may already have detected the change.
                        return
                    time.sleep(.005)
                raise AssertionError("The first two chunks never reached disk")
            elif not clipped.wait(6):
                raise AssertionError("Missing clip signal")
        if kind in large_files:
            assert len(block) <= 20 * 1024 * 1024
            return self.respond(block, 206)
        if kind == "reconnect" and attempt <= 5:
            self.send_response(200)
            self.send_header("Content-Length", str(len(block)))
            self.end_headers()
            if attempt <= 3:
                # One committed chunk and some uncommitted bytes. Wait for the
                # client to close the connection before making further progress.
                self.wfile.write(block[:attempt * 131072 + 127])
                wait_for_close(self)
            self.close_connection = True
            return
        if kind == "interrupted" and start == "0":
            # Stop after five complete SDK chunks and part of the next one.
            self.send_response(200)
            self.send_header("Content-Length", str(len(block)))
            self.end_headers()
            self.wfile.write(block[:2 * 1024 * 1024 + 123])
            self.close_connection = True
            return
        if kind == "oversized":
            block += b"x"
        if kind == "corrupt" and start == "0":
            block = bytes([block[0] ^ 1]) + block[1:]
        if kind == "truncated":
            block = block[:-1]
        self.respond(block)

def wait_for_close(handler):
    handler.connection.settimeout(4)
    try:
        assert not handler.rfile.read(1)
    except ConnectionResetError:
        pass

class Tunnel(http.server.BaseHTTPRequestHandler):
    """Serve one CONNECT to the local fixture only. Never forward a client-supplied host."""
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_CONNECT(self):
        if hasattr(self.server, "reject"):
            self.server.checked += 1
            return self.send_error(self.server.reject)
        if self.path != "127.0.0.1:" + str(server.server_port):
            return self.send_error(403)
        expected = self.server.auth
        if self.headers.get_all("Proxy-Authorization", []) != expected or "Authorization" in self.headers:
            return self.send_error(407)
        with range_lock:
            self.server.checked += 1
        self.send_response(200)
        self.end_headers()
        self.wfile.flush()
        self.handle_one_request()
        self.close_connection = True

    def do_GET(self):
        if "Proxy-Authorization" in self.headers or "Authorization" in self.headers:
            return self.send_error(403)
        if self.path.startswith("/routed/") and getattr(server, "stream_quota", False) and self.server is spare:
            self.send_response(509)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path.startswith("/abortstall/"):
            _, _, part = self.path.split("/")
            start, _, end = part.partition("-")
            raw = cipher[int(start):int(end)+1 if end else len(cipher)]
            self.send_response(206)
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw[:16384])
            self.wfile.flush()
            wait_for_close(self)
            return
        if self.path.startswith(("/singletrickle/", "/tailtrickle/")):
            _, kind, part = self.path.split("/")
            tail = kind == "tailtrickle"
            with range_lock:
                (tail_requests if tail else single_slot_requests).append((self.server, part))
            raw = cipher[int(part):]
            self.send_response(206)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Connection", "close")
            self.end_headers()
            if self.server is first:
                prefix = len(raw) - 8192 if tail else 512
                try:
                    self.wfile.write(raw[:prefix])
                    for i in range(prefix, prefix + (190 if tail else 140)):
                        time.sleep(.2)
                        self.wfile.write(raw[i:i + 1])
                except OSError:
                    pass  # The first tunnel should be closed by the client.
            else:
                self.wfile.write(raw)
            return
        if self.path.startswith("/trickle/"):
            _, _, part = self.path.split("/")
            start, _, end = part.partition("-")
            raw = large_cipher[int(start):int(end)+1 if end else len(large_cipher)]
            with range_lock:
                trickle_requests.append((self.server, part))
                initial = len(trickle_requests) <= 3
            if initial:
                trickle_wave.wait()
            self.send_response(206)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Connection", "close")
            self.end_headers()
            if self.server is first:
                # A useful initial burst, then constant traffic too slow to
                # finish. An idle timer alone cannot detect this failure.
                try:
                    self.wfile.write(raw[:32768])
                    for i in range(32768, 32768 + 80):
                        time.sleep(.2)
                        self.wfile.write(raw[i:i + 1])
                except OSError:
                    pass  # Expected client abort after comparing peer rates.
            elif self.server is second:
                self.wfile.write(raw[:127])
            else:
                self.wfile.write(raw)
            return
        if self.path.startswith(("/quotaexit/", "/quotaagain/")):
            with range_lock:
                port = self.server.server_port
                quota_exits.append((self.path.split("/")[1], port))
                exhausted = next(p for _, p in quota_exits if p) == port
            if exhausted:
                self.send_response(509)
                self.send_header("Content-Length", "0")
                self.send_header("X-MEGA-Time-Left", "120")
                self.end_headers()
                return
            start, _, end = self.path.split("/")[-1].partition("-")
            raw = cipher[int(start):int(end)+1 if end else len(cipher)]
            self.send_response(206)
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)
            return
        if self.path.startswith("/coolrecover/"):
            _, _, part = self.path.split("/")
            start, _, end = part.partition("-")
            with range_lock:
                cooldown_attempts.append((int(start), time.monotonic()))
                initial = len(cooldown_attempts) == 1
            block = cipher[int(start):int(end)+1 if end else len(cipher)]
            self.send_response(206)
            self.send_header("Content-Length", str(len(block)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(block[:131072 + 127] if initial else block)
            return
        if self.path.startswith("/stalled/"):
            _, _, part = self.path.split("/")
            start, _, end = part.partition("-")
            with range_lock:
                seen = tunnels.setdefault(end, [])
                seen.append(int(start))
                initial = len(seen) == 1
            block = cipher[int(start):int(end)+1 if end else len(cipher)]
            self.send_response(206)
            self.send_header("Content-Length", str(len(block)))
            self.send_header("Connection", "close")
            self.end_headers()
            if initial:
                # Both connections are open. Only one gets any data, so the
                # other can recover only via the libcurl progress callback.
                stalled.wait()
                if start == "0":
                    self.wfile.write(block[:131072 + 127])
                wait_for_close(self)
            else:
                self.wfile.write(block)
            return
        if self.path.startswith(("/scale/", "/broken/")):
            kind, part = self.path[1:].split("/")
            start, _, end = part.partition("-")
            source = large_cipher if kind == "scale" else cipher
            raw = source[int(start):int(end)+1 if end else len(source)]
            if kind == "scale":
                if calls[kind] == 2:
                    with range_lock:
                        scale_requests.append(self.server.server_port)
                        index = len(scale_requests)
                    # Allow the first body to start the ramp. Freeze the next
                    # 23 requests until every slot has acquired its own tunnel.
                    if 2 <= index <= 24:
                        scale_wave.wait()
                else:
                    time.sleep(0.018)
            else:
                with range_lock:
                    broken_offsets.append(int(start))
                if self.server is first:
                    # Terminate after one complete SDK chunk plus a partial chunk.
                    self.send_response(206)
                    self.send_header("Content-Length", str(len(raw)))
                    self.send_header("Connection", "close")
                    self.end_headers()
                    self.wfile.write(raw[:131072 + 127])
                    return
            self.send_response(206)
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(raw)
            return
        rotating = self.path.startswith("/rotate/")
        recovering = self.path.startswith("/recover/")
        if not rotating and not recovering and not self.path.startswith("/routed/"):
            return self.send_error(403)
        if rotating:
            if self.server is spare:
                used_spare.set()
            elif self.server is first and not used_spare.wait(timeout=6):
                return self.send_error(500)
        upstream = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=5)
        upstream.request("GET", self.path, headers={"X-Test-Tunnel": "1"})
        response = upstream.getresponse()
        part = response.read()
        upstream.close()
        with range_lock:
            if recovering:
                self.server.recovered += len(part)
            elif rotating:
                self.server.rotated += len(part)
            else:
                self.server.transferred += len(part)
        self.send_response(response.status)
        self.send_header("Content-Length", str(len(part)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(part)

with tempfile.TemporaryDirectory() as work, LoopbackServer(("127.0.0.1", 0), Server) as server, \
        LoopbackServer(("127.0.0.1", 0), Tunnel) as first, \
        LoopbackServer(("127.0.0.1", 0), Tunnel) as second, \
        LoopbackServer(("127.0.0.1", 0), Tunnel) as spare, socks4_proxy(server.server_port) as four:
    broken_offsets = []
    scale_wave = threading.Barrier(23, timeout=7)
    scale_requests = []
    desktop = sys.argv[1] in ("--stream", "--queue")
    extra = [LoopbackServer(("127.0.0.1", 0), Tunnel) for _ in range(1 if desktop else 22)]
    for p in extra:
        p.auth, p.checked = [], 0
        threading.Thread(target=p.serve_forever, args=(.03,), daemon=True).start()
    offline = []
    for status in (() if desktop else (509, 407, 403, 429)):
        bad = LoopbackServer(("127.0.0.1", 0), Tunnel)
        bad.reject, bad.checked = status, 0
        offline.append(bad)
        threading.Thread(target=bad.serve_forever, args=(.03,), daemon=True).start()
    origin = "http://127.0.0.1:" + str(server.server_port)
    path = pathlib.Path(work, "reference.bin")
    path.write_bytes(data)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    for proxy, pair in ((first, b"local-a:ab?"), (second, b"local-b:c:d"), (spare, None)):
        proxy.auth = ["Basic " + base64.b64encode(pair).decode("ascii")] if pair else []
        proxy.recovered = 0
        proxy.checked = 0
        proxy.rotated = 0
        proxy.transferred = 0
        threading.Thread(target=proxy.serve_forever, daemon=True).start()
    try:
        print("Loopback servers ready:", sys.argv[1] if desktop else "protocol", flush=True)
        if sys.argv[1] == "--stream":
            import socket
            import urllib.parse
            class Forward(http.server.BaseHTTPRequestHandler):
                counts = []
                def log_message(self, *_):
                    pass
                def do_POST(self):
                    assert self.headers["Proxy-Authorization"] == "Basic " + base64.b64encode(b"demo:local-test").decode()
                    target = urllib.parse.urlsplit(self.path)
                    assert target.netloc == f"127.0.0.1:{server.server_port}"
                    Forward.counts.append(self.command)
                    body = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                    conn = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=5)
                    conn.request(self.command, target.path, body)
                    reply = conn.getresponse()
                    result = reply.read()
                    self.send_response(reply.status)
                    self.send_header("Content-Length", str(len(result)))
                    self.end_headers()
                    self.wfile.write(result)
                    conn.close()
                do_GET = do_POST
            proxy = LoopbackServer(("127.0.0.1", 0), Forward)
            threading.Thread(target=proxy.serve_forever, daemon=True).start()
            for route, general in [(0, 0), (spare.server_port, 0), (0, proxy.server_port), (spare.server_port, proxy.server_port)]:
                spare.checked = 0
                Forward.counts.clear()
                server.stream_test = True
                server.stream_route = bool(route)
                server.stream_quota = bool(route and general)
                extra[0].checked = 0
                extra[0].transferred = 0
                if server.stream_quota:
                    route = f"{route},{extra[0].server_port}"
                with socket.socket() as sock:
                    sock.bind(("127.0.0.1", 0))
                    port = sock.getsockname()[1]
                flag = pathlib.Path(work, "url")
                print("Streaming: proxy route", bool(route), "general proxy", bool(general), flush=True)
                proc = subprocess.Popen([sys.argv[2], "--stream", origin, str(port), str(route), str(flag), str(general)])
                try:
                    startup = process_timeout(12.5)
                    started = time.monotonic()
                    while True:
                        if flag.exists() and flag.stat().st_size:
                            break
                        assert proc.poll() is None, proc.returncode
                        if startup is not None and time.monotonic() - started >= startup:
                            raise TimeoutError("Streaming process did not publish its URLs")
                        time.sleep(.025)
                    url, other = map(urllib.parse.urlsplit,flag.read_text().splitlines())
                    assert other.path != url.path and other.port == url.port
                    assert url.hostname == "localhost" and url.port == port and url.path.startswith("/megabasterd2/streaming/")
                    def fetch(method, span, expected, body, path=url.path):
                        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                        conn.request(method, path, headers={"Range": span} if span else {})
                        res = conn.getresponse()
                        assert res.status == expected, res.status
                        assert res.read() == body, (method, span)
                        conn.close()
                    n = len(data)
                    fetch("HEAD", "", 200, b"")
                    fetch("GET", "bytes=-23", 206, data[-23:], other.path)
                    fetch("GET", f"bytes={n}-", 416, b"", other.path)
                    fetch("GET", "bytes=3-28", 206, data[3:29])
                    fetch("GET", f"bytes={n-4}-{n+6}", 206, data[-4:]+data[:7])
                    fetch("GET", "bytes=-23", 206, data[-23:])
                    fetch("GET", f"bytes={2*n-8}-", 206, data[-8:])
                    fetch("GET", f"bytes={2*n}-", 416, b"")
                    fetch("GET", "bytes=1-2,3-4", 416, b"")
                    fetch("GET", "", 404, b"", "/wrong")
                    if not route:
                        # All eight reads must reach the origin before any can return.
                        from concurrent.futures import ThreadPoolExecutor
                        server.stream_gate = threading.Barrier(8, timeout=4)
                        with ThreadPoolExecutor(max_workers=8) as pool:
                            jobs = [pool.submit(fetch, "GET", f"bytes={i}-{i+95}", 206, data[i:i+96])
                                    for i in range(4096, 4096 * 9, 4096)]
                            for job in jobs:
                                job.result()
                        server.stream_gate = None
                    fetch("GET", "", 200, data+data)
                    assert bool(spare.checked) == bool(route)
                    if server.stream_quota:
                        assert extra[0].transferred >= 2*n and spare.checked == 1, (extra[0].transferred, spare.checked)
                    assert ("POST" in Forward.counts) == bool(general)
                    assert ("GET" in Forward.counts) == bool(general and not route)
                finally:
                    flag.unlink(missing_ok=True)
                    try:
                        result = proc.wait(timeout=process_timeout(12))
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait()
                        raise
                    assert result == 0
            sys.exit(0)
        if sys.argv[1] == "--queue":
            for mode in ("stop", "crash"):
                folder = pathlib.Path(work, mode)
                folder.mkdir()
                cmd = [sys.argv[2], "--local-recovery", origin, str(folder)]
                server.interrupt = True
                print("Recovery:", mode, flush=True)
                stopped = subprocess.run(cmd + [mode], timeout=process_timeout(12))
                assert stopped.returncode == (42 if mode == "crash" else 0), (mode, stopped.returncode)
                server.interrupt = False
                ranges["localresume"] = []
                subprocess.run(cmd + ["resume"], timeout=process_timeout(12), check=True)
                starts = [int(span.partition("-")[0]) for span in ranges["localresume"]]
                assert starts and min(starts) == 393216, (mode, starts)
                assert (folder / "local.bin").read_bytes() == data and not list(folder.glob("*.mctemp"))
                print(mode, "resumed without a saved link at byte", min(starts))
            stage = pathlib.Path(work, "queue")
            stage.mkdir()
            result = subprocess.run([sys.argv[2], "--wait-links", origin, str(stage), str(spare.server_port), str(extra[0].server_port)],
                                    timeout=process_timeout(33), stdout=subprocess.PIPE, env=dict(os.environ, NO_PROXY="*", no_proxy="*"))
            if result.returncode:
                raise RuntimeError(f"queue exit {result.returncode}, metadata {batch_info}, data {batch_data}, "
                                   f"resolutions {calls}, requests {ranges}, clip {clipped.is_set()}, retry {retried}")
            assert len(batch_info) == 5 and batch_info[1] - batch_info[0] >= 0.99, batch_info
            for kind in ("batchA", "batchB"):
                assert batch_retry[kind] - batch_data[kind] >= 0.99, (kind, batch_retry, batch_data)
            assert calls["batchA"] == 2 and calls["batchB"] == 2
            assert (stage / "file.bin").read_bytes() == data
            assert (stage / "file (2).bin").read_bytes() == data
            assert clipped.is_set() and min(retried) == 131072, retried
            assert (stage / "file (3).bin").read_bytes() == data and not list(stage.glob("*.mctemp"))
            if b"Protected proxy recovery passed" in result.stdout:
                assert len(cooldown_attempts) >= 2, cooldown_attempts
                assert [offset for offset, _ in cooldown_attempts[:2]] == [0, 131072], cooldown_attempts
                assert cooldown_attempts[1][1] - cooldown_attempts[0][1] >= 0.99, cooldown_attempts
                assert (stage / "file (4).bin").read_bytes() == data
                exits = [port for kind, port in quota_exits if kind == "quotaexit"]
                again = [port for kind, port in quota_exits if kind == "quotaagain"]
                # Direct workers can have parallel requests in flight before the first 509.
                assert exits[0] == 0 and set(exits) == {0, spare.server_port, extra[0].server_port}, quota_exits
                denied = next(port for port in exits if port)
                assert 0 not in exits[exits.index(denied):], exits
                assert again and set(again) == set(exits) - {0, denied}, quota_exits
                assert (stage / "quotaexit.bin").read_bytes() == data
                assert (stage / "quotaagain.bin").read_bytes() == data
                print("Direct 509, proxy 509, second proxy and subsequent job passed")
                print("Protected download resumed at 131072 after the proxy cooldown with exact bytes")
            print("Batch recovery passed, 429, 509, local truncation, retry, three names and exact bytes")
            sys.exit(0)
        check = subprocess.run([sys.argv[1], origin, str(path), str(first.server_port), str(second.server_port), str(spare.server_port),
                                *(str(p.server_port) for p in offline + extra), str(four.server_address[1])],
                               timeout=process_timeout(60), stdout=subprocess.PIPE,
                               env=dict(os.environ, NO_PROXY="*", no_proxy="*"))
        print(check.stdout.decode().strip(), flush=True)
        check.check_returncode()
        # Fresh OS processes, private destinations and an independently encrypted file.
        def step(folder, kind, mode, expected=0):
            print("Checkpoint:", kind, mode, flush=True)
            p = subprocess.run([sys.argv[1], "--checkpoint", origin, str(folder), kind, mode],
                               timeout=process_timeout(10), stdout=subprocess.PIPE, env=dict(os.environ, NO_PROXY="*", no_proxy="*"))
            assert p.returncode == expected, (kind, mode, p.returncode, ranges.get(kind))
            return int(p.stdout.strip()) if p.stdout.strip() else 0

        def verify(folder):
            output = folder / "file.bin"
            assert output.read_bytes() == data and list(folder.iterdir()) == [output]
            output.unlink()

        stage = pathlib.Path(work, "resume")
        stage.mkdir()
        for kind, mode in (("soft", "shutdown"), ("hard", "crash"), ("torn", "crash"),
                           ("changed", "crash"), ("sparse", "gap"), ("finished", "complete-cut"),
                           ("excess", "complete-cut")):
            step(stage, kind, mode, 0 if mode == "shutdown" else 73)
            [pending] = list(stage.iterdir())
            assert pending.name.endswith(".mctemp") and pending.is_dir()
            partial, ledger = pending / "download", pending / "chunks"
            assert partial.is_file() and ledger.is_file()
            journal = ledger.read_bytes()
            assert fullkey not in journal and origin.encode() not in journal
            first_wave = len(ranges[kind])
            if kind == "excess":
                with partial.open("ab") as output:
                    output.write(b"stale tail")
            if kind == "torn":
                ledger.write_bytes(journal[:-5])
            if kind == "changed":
                with partial.open("r+b") as output:
                    output.seek(131072 + 200)
                    output.write(b"changed")
            loaded = step(stage, kind, "restore")
            requests = ranges[kind][first_wave:]
            if kind == "sparse":
                assert loaded == len(data) - 4718592 and requests == ["0-4718591"], (loaded, requests)
            elif kind in ("finished", "excess"):
                assert loaded == len(data) and not requests, (loaded, requests)
            elif kind == "changed":
                assert loaded == 524288 and requests == ["131072-393215", "786432"], (loaded, requests)
            elif kind == "torn":
                assert loaded == 393216 and requests == ["393216"], (loaded, requests)
            else:
                assert loaded == 786432 and requests == ["786432"], (loaded, requests)
            verify(stage)
            print("Process recovery", kind, loaded, requests)
        scratch = pathlib.Path(work, "scratch")
        scratch.mkdir()
        step(stage, "alternate", "crash", 73)
        [pending] = list(scratch.iterdir())
        assert not list(stage.iterdir()) and (pending / "download").is_file()
        detached = scratch.with_name("detached")
        scratch.rename(detached)
        step(stage, "alternate", "offline")
        assert not list(stage.iterdir()) and not scratch.exists()
        detached.rename(scratch)
        assert step(stage, "alternate", "restore") == 786432
        assert ranges["alternate"] == ["0", "786432"] and not list(scratch.iterdir())
        verify(stage)
        step(stage, "alternate", "cancel")
        assert not list(scratch.iterdir()) and not list(stage.iterdir())
        print("Alternate download folder survived a crash and a disconnected drive")
        step(stage, "replaced", "crash", 73)
        assert not step(stage, "replaced", "restore")
        assert ranges["replaced"] == ["0", "0"] and (stage / "file.bin").read_bytes() == replacement
        (stage / "file.bin").unlink()
        step(stage, "occupied", "shutdown")
        (stage / "file.bin").write_bytes(b"keep")
        step(stage, "occupied", "unsafe")
        assert (stage / "file.bin").read_bytes() == b"keep"
        (stage / "file.bin").unlink()
        assert step(stage, "occupied", "restore") == 786432
        verify(stage)
        for kind, mode, retained in (("clipend", "clip-end", 8912896), ("clipmiddle", "clip-middle", 393216)):
            step(stage, kind, mode)
            [pending] = list(stage.glob("*.mctemp/download"))
            assert not (stage / "file.bin").exists() and pending.is_file()
            first_wave = len(ranges[kind])
            assert step(stage, kind, "restore") == retained
            assert ranges[kind][first_wave:] == [str(retained)], ranges[kind]
            verify(stage)
        print("Truncated local files recovered from the last intact chunk without publishing a hole")
        step(stage, "collision", "race")
        assert (stage / "file.bin").read_bytes() == b"keep"
        assert len(list(stage.glob("*.mctemp/download"))) == 1, "Publication lost a verified workspace"
        step(stage, "collision", "unsafe")
        assert (stage / "file.bin").read_bytes() == b"keep"
        (stage / "file.bin").unlink()
        assert step(stage, "collision", "restore") == len(data)
        assert ranges["collision"] == ["0"]
        verify(stage)
        print("Late collision preserved verified bytes and required no extra file requests")
        step(stage, "cancel", "cancel")
        assert list(stage.iterdir()) == []
        step(stage, "cleanup", "shutdown")
        [pending] = list(stage.iterdir())
        other = pending / "unrelated.txt"
        other.write_bytes(b"untouched")
        step(stage, "cleanup", "clean")
        assert list(pending.iterdir()) == [other] and other.read_bytes() == b"untouched"
        step(stage, "cleanup", "unsafe")
        assert other.read_bytes() == b"untouched"
        other.unlink()
        pending.rmdir()
        step(stage, "corrupt", "badmac")
        assert list(stage.iterdir()) == []

        if b"Verified two local" in check.stdout:
            assert four.modes == ["4", "4a"], four.modes
            print("Verified SOCKS4 IPv4 and SOCKS4a hostname on the wire")
            assert len(set(scale_requests[1:24])) == 23, scale_requests
            assert broken_offsets == [0, 131072], broken_offsets
            assert single_slot_requests == [(first, "0"), (second, "0")], single_slot_requests
            print("Single slot recovered on the idle spare without a prior rate sample")
            # After the first eight chunks (4.5 MiB), each full chunk is 1 MiB.
            boundary = 36 * 131072
            boundary += (len(cipher) - 8192 - boundary) // 1048576 * 1048576
            assert tail_requests == [(first, "0"), (second, str(boundary))], tail_requests
            print("Tail recovered at chunk boundary", boundary)
            assert len(trickle_requests) == 5, trickle_requests
            assert {p for p, _ in trickle_requests[:3]} == {first, second, spare}
            lost = {part for p, part in trickle_requests[:3] if p is not spare}
            assert len(lost) == 2 and {part for p, part in trickle_requests[3:] if p is spare} == lost
            print("Three concurrent tunnels: healthy peer recovered both interrupted and trickling ranges")
            assert all(p.checked for p in (first, second, spare))
            assert all(p.checked == 3 for p in offline), [p.checked for p in offline]
            assert spare.recovered >= 2 * len(data)
            assert sum(p.recovered for p in (first, second, spare)) == 4 * len(data)
            print("Verified separate credentials on two CONNECT routes, a plain spare and clean API and data requests")
            print("MegaCrypter data through local routes", first.transferred, second.transferred)
            assert first.transferred and second.transferred and first.transferred + second.transferred == 2 * len(data)
            moved = [p.rotated for p in (first, second, spare)]
            assert all(moved) and sum(moved) == len(large_cipher) and len(ranges["rotate"]) == 3
            print("Two rotating slots used three local routes", moved)
            assert calls["stalled"] == 1 and len(tunnels) == 2, tunnels
            assert len(tunnels[""]) == 2 and tunnels[""][0] == tunnels[""][1], tunnels
            assert [0, 131072] in tunnels.values(), tunnels
            print("Reconnected both stalled tunnels, preserved the committed chunk", tunnels)
        assert calls["renew"] == 2
        assert calls["reconnect"] == 1
        assert ranges["reconnect"] == ["0", "131072", "393216"] + ["786432"] * 3, ranges["reconnect"]
        assert ranges["single"] == ["0"]
        assert ranges["interrupted"] == ["0", str(15 * 131072)]
        assert len(ranges["parallel"]) == 6
        assert len(ranges["large"]) == 3
        assert all(len(ranges[k]) >= 3 for k in ("shareda", "sharedb"))
        print("Verified", len(large_cipher), "bytes in three bounded HTTP 206 responses")
        print("Verified one continuous GET, six simultaneous GETs and chunk-aligned recovery")
    finally:
        for p in offline + extra:
            p.shutdown()
            p.server_close()
        server.shutdown()
        first.shutdown()
        second.shutdown()
        spare.shutdown()
