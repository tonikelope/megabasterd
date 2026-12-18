"""Only accept SOCKS4/4a CONNECT to a fixed local test server."""

from contextlib import contextmanager
import select
import socket
import socketserver
import threading


@contextmanager
def socks4_proxy(origin_port):
    class Handler(socketserver.StreamRequestHandler):
        def handle(self):
            self.connection.settimeout(5)
            header = self.rfile.read(8)
            if header[:4] != b"\x04\x01" + origin_port.to_bytes(2, "big"):
                return
            user = b"fixture-socks\x00"
            if self.rfile.read(len(user)) != user:
                return
            if header[4:] == b"\x00\x00\x00\x01":
                if self.rfile.read(10) != b"localhost\x00":
                    return
                mode = "4a"
            elif header[4:] == b"\x7f\x00\x00\x01":
                mode = "4"
            else:
                return
            with socket.create_connection(("127.0.0.1", origin_port), timeout=5) as origin:
                self.server.modes.append(mode)
                self.connection.sendall(b"\x00\x5a" + header[2:])
                peers = {origin: self.connection, self.connection: origin}
                while True:
                    readable, _, _ = select.select(list(peers), [], [], 5)
                    if not readable:
                        break
                    for peer in readable:
                        data = peer.recv(65536)
                        if not data:
                            return
                        peers[peer].sendall(data)

    with socketserver.ThreadingTCPServer(("127.0.0.1", 0), Handler) as server:
        server.modes = []
        thread = threading.Thread(target=server.serve_forever, args=(0.02,), daemon=True)
        thread.start()
        try:
            yield server
        finally:
            server.shutdown()
            thread.join()
