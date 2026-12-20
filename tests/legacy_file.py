"""Exercise SDK metadata, transfer authorization and recovery without a MEGA account."""
import http.server
import json
import os
import subprocess
import sys
import tempfile
import threading

requests = []


class Fixture(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        replies = []
        for cmd in json.loads(self.rfile.read(int(self.headers["Content-Length"]))):
            if cmd["a"] != "g":
                replies.append(-2)
                continue
            requests.append((cmd.get("p"), cmd.get("n"), cmd.get("en"), bool(cmd.get("g"))))
            # The all-zero synthetic file key opens attributes for fixture.bin.
            replies.append(-9 if cmd.get("g") else
                           {"s": 123, "at": "aVJOgg7HPAr9iZhVwlD-eBCyf3KXz7h7Nop0whJ7Vpg"})
        data = json.dumps(replies, separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


with http.server.ThreadingHTTPServer(("127.0.0.1", 0), Fixture) as server, tempfile.TemporaryDirectory() as tmp:
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        result = subprocess.run([sys.argv[1], str(server.server_port)], cwd=tmp, timeout=14,
                                env=dict(os.environ, NO_PROXY="*", no_proxy="*"))
    finally:
        server.shutdown()
        print(requests, flush=True)
    result.check_returncode()
    assert requests == [(None, "AbCdEf12", "ZyXwVu98", False),
                        (None, "AbCdEf12", "ZyXwVu98", True),
                        ("AbCdEf12", None, None, False)]
