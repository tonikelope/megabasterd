"""Exercise SmartProxy setup, anonymous MEGA requests and verified transfers over local TLS."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from contextlib import ExitStack

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "transport"))
from process_budget import process_timeout
from loopback import HOST, tls_context
from loopback_http import LoopbackServer

API = "g.api.mega.co.nz"
STORE = "fixture.userstorage.mega.co.nz"


class Handler(http.server.BaseHTTPRequestHandler):
    def do_CONNECT(self):
        host = self.path.removesuffix(":443")
        assert host in (API, STORE) and self.path == host + ":443"
        assert "Proxy-Authorization" not in self.headers
        case = self.server.case
        if isinstance(case, int):
            self.server.checked = True
            self.send_error(case)
            return
        if case == "reject" and host == STORE:
            self.server.checked = True
            self.send_error(400)
            return
        self.send_response_only(200, "Connection established")
        self.end_headers()
        self.connection.settimeout(7)
        with context.wrap_socket(self.connection, server_side=True) as tls:
            with tls.makefile("rb") as stream:
                start = stream.readline()
                headers = http.client.parse_headers(stream)
                assert headers["Host"] == host
                assert not any(h in headers for h in ("Authorization", "Proxy-Authorization", "Cookie"))
                status = 200
                if host == API:
                    assert start.startswith(b"POST /cs?id=") and b"&" not in start
                    request = json.loads(stream.read(int(headers["Content-Length"])))
                    assert request == [{"a": "g", "g": 1, "ssl": 2, "p": "ABCDEFGH"}]
                    url = "https://" + STORE + "/ticket"
                    if case == "unsafe":
                        url = "https://127.0.0.1/private"
                    reply = {"s": 256, "g": url}
                    body = json.dumps([-9 if case == "missing" else reply]).encode()
                    if case in ("unsafe", "missing"):
                        self.server.checked = True
                else:
                    assert start.startswith(b"GET /ticket/0-255 HTTP/")
                    self.server.checked = True
                    status = {"quota": 509, "limit": 429, "redirect": 302}.get(case, 200)
                    body = {"wrong": bytes(256), "short": encrypted[:-1],
                            "oversize": encrypted + b"x"}.get(case, encrypted)
                tls.sendall(f"HTTP/1.1 {status} Fixture\r\nContent-Length: {len(body)}\r\n"
                            "Connection: close\r\n\r\n".encode() + body)


with tempfile.TemporaryDirectory() as temporary, ExitStack() as stack:
    context, ca = tls_context(sys.argv[2], Path(temporary), san=f"DNS:{API},DNS:{STORE}")
    encrypted = subprocess.run([sys.argv[2], "enc", "-aes-128-ctr", "-K", "0" * 32, "-iv", "0" * 32],
                               input=bytes(range(256)), capture_output=True, check=True,
                               env={k: v for k, v in os.environ.items() if k != "LD_LIBRARY_PATH"}).stdout
    servers = []
    for case in ("ok", "quota", "wrong", "short", "oversize", "unsafe", "reject", "limit", "quota", "missing",
                 400, 403, 407, 418, 429, 502, 503, 504, 509, "reject"):
        server = stack.enter_context(LoopbackServer((HOST, 0), Handler))
        server.case = case
        server.checked = False
        servers.append(server)
        threading.Thread(target=server.serve_forever, kwargs={"poll_interval": 0.05}, daemon=True).start()
        stack.callback(server.shutdown)
    ports = [str(server.server_port) for server in servers]
    subprocess.run([sys.argv[1], "--proxy-list-test", *ports[:2]],
                   env=dict(os.environ, MB2_TEST_PROXY_CA=str(ca), MB2_NEGATIVE_PROBES=",".join(ports[2:10]),
                            MB2_REJECTED_PROBES=",".join(ports[10:])),
                   timeout=process_timeout(30), check=True)
    assert all(s.checked for s in servers)
