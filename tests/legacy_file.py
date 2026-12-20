"""Exercise SDK metadata, transfer authorization and recovery without a MEGA account."""
import http.server
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parent / "transport"))
from process_budget import process_timeout
from loopback_http import LoopbackServer


# Fixed MEGA test vectors using the same format as mega/megacrypter_fixture.py.
content = b"MegaBasterd2 test file"
encrypted = bytes.fromhex("d0a7e45694b2c7ca5d7fb31fae28a4d66439a1e8ec30")
requests = []


class Fixture(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        if self.path.startswith("/data/"):
            self.send_response(200)
            self.send_header("Content-Length", str(len(encrypted)))
            self.end_headers()
            self.wfile.write(encrypted)
            return
        replies = []
        for cmd in json.loads(self.rfile.read(int(self.headers["Content-Length"]))):
            if cmd["a"] != "g":
                replies.append(-2)
                continue
            folder = parse_qs(urlsplit(self.path).query).get("n")
            requests.append((cmd.get("p"), cmd.get("n"), cmd.get("en"), folder, bool(cmd.get("g"))))
            # Refuse metadata without the folder context used by Java 8.x.
            if cmd.get("n") and not cmd.get("en") and (folder != ["ZyXwVu98"] or not cmd.get("g")):
                replies.append(-2)
                continue
            reply = {"s": len(content), "at": "ziHCcIgVF8IvKsuk217bvnxm5e8R-lYd1QlNPUoE68Q"}
            if cmd.get("g"):
                if folder or self.server.available:
                    reply["g"] = f"http://127.0.0.1:{self.server.server_port}/data"
                else:
                    reply = -9
            replies.append(reply)
        data = json.dumps(replies, separators=(",", ":")).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


def scenario(available):
    requests.clear()
    with LoopbackServer(("127.0.0.1", 0), Fixture) as server, tempfile.TemporaryDirectory() as tmp:
        print("Legacy loopback server ready, available:", available, flush=True)
        server.available = available
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            result = subprocess.run([sys.argv[1], str(server.server_port), "available" if available else "revoked"], cwd=tmp, timeout=process_timeout(14),
                                    env=dict(os.environ, NO_PROXY="*", no_proxy="*"))
        finally:
            server.shutdown()
            print(requests, flush=True)
        result.check_returncode()
        metadata = (None, "AbCdEf12", None, ["ZyXwVu98"], True)
        batch = [(None, f"Test{1000 + i}", None, ["ZyXwVu98"], True)
                 for i in range(53 if available else 1)]
        assert requests == batch + [metadata,
                            (None, "AbCdEf12", "ZyXwVu98", None, True),
                            ("AbCdEf12", None, None, None, False)]

        file = Path(tmp, "fixture.bin")
        if available:
            assert file.read_bytes() == content
        else:
            assert not file.exists()


scenario(False)
scenario(True)
