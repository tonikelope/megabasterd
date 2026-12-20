"""Exercise HTTPS CONNECT, TLS, negative responses and export without external traffic."""
import http.server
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


class Handler(http.server.BaseHTTPRequestHandler):
    def do_CONNECT(self):
        if self.path != "mega.nz:443" or "Proxy-Authorization" in self.headers:
            self.send_error(403)
            return
        self.send_response_only(200, "Connection established")
        self.end_headers()
        self.connection.settimeout(7)
        with context.wrap_socket(self.connection, server_side=True) as tls:
            request = b""
            while b"\r\n\r\n" not in request and len(request) < 4096:
                chunk = tls.recv(4096)
                if not chunk:
                    return
                request += chunk
            if (not request.startswith(b"HEAD / HTTP/") or b"Host: mega.nz" not in request
                    or b"Authorization:" in request or b"Cookie:" in request):
                return
            self.server.checked = True
            tls.sendall(b"HTTP/1.1 " + self.server.status + b"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")


with tempfile.TemporaryDirectory() as temporary, ExitStack() as stack:
    context, ca = tls_context(sys.argv[2], Path(temporary), san="DNS:mega.nz")
    servers = []
    for status in (b"200 OK", b"509 Bandwidth Limit Exceeded"):
        server = stack.enter_context(LoopbackServer((HOST, 0), Handler))
        server.status = status
        server.checked = False
        servers.append(server)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        stack.callback(server.shutdown)
    subprocess.run([sys.argv[1], "--proxy-list-test", *(str(s.server_port) for s in servers)],
                   env=dict(os.environ, MB2_TEST_PROXY_CA=str(ca)), timeout=process_timeout(20), check=True)
    assert all(s.checked for s in servers)
