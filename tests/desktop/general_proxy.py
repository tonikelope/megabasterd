"""Verify the actual handshake, authentication and route of each general proxy."""
import asyncio
import os
from pathlib import Path
import sys
import subprocess
import tempfile
from contextlib import AsyncExitStack, closing
from collections import Counter

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "transport"))
from process_budget import process_timeout
from loopback import HOST, close, port, tls_context, tunnel


async def run(folder):
    tls, ca = tls_context(sys.argv[2], folder, san="DNS:mega.nz,IP:127.0.0.1")
    counts = Counter()
    failures = []

    async def checked(handler, *args):
        # asyncio otherwise only logs exceptions raised by server callbacks.
        try:
            await handler(*args)
        except Exception as error:
            failures.append(error)

    async def origin(reader, writer):
        try:
            try:
                request = await reader.readuntil(b"\r\n\r\n")
            except (asyncio.IncompleteReadError, ConnectionResetError) as error:
                # The first client rejects the hostname before sending HTTP.
                # Depending on TLS version, the server may already be connected.
                if getattr(error, "partial", b"") or counts:
                    raise
                counts["empty_tls"] += 1
                return
            assert b"proxy-authorization:" not in request.lower()
            method, path, _ = request.split(b" ", 2)
            if method == b"POST":
                assert await reader.readexactly(4) == b"demo"
            counts[method] += 1
            if path == b"/redirect":
                writer.write(b"HTTP/1.1 302 Found\r\nLocation: /ok\r\nContent-Length: 0\r\n\r\n")
            else:
                writer.write(b"HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\n")
                if method != b"HEAD":
                    writer.write(b"ok")
            await writer.drain()
        finally:
            await close(writer)

    async def serve(kind, reader, writer):
        upstream = None
        read = reader.readexactly
        try:
            if kind in ("https", "http"):
                headers = await reader.readuntil(b"\r\n\r\n")
                assert headers.startswith(b"CONNECT mega.nz:443 HTTP/")
                if b"proxy-authorization: basic dxnlcjpwyxnz" not in headers.lower():
                    writer.write(b"HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n")
                    await writer.drain()
                    return
                writer.write(b"HTTP/1.1 200 Connection established\r\n\r\n")
            elif kind == "socks5h":
                assert await read(1) == b"\x05"
                assert 2 in await read((await read(1))[0])
                writer.write(b"\x05\x02")
                assert await read(11) == b"\x01\x04user\x04pass"
                writer.write(b"\x01\x00")
                assert await read(14) == b"\x05\x01\x00\x03\x07mega.nz\x01\xbb"
                writer.write(b"\x05\x00\x00\x01\x7f\x00\x00\x01\x01\xbb")
            else:
                assert await read(4) == b"\x04\x01\x01\xbb"
                address = await read(4)
                assert address[:3] == b"\0\0\0" and address[3]
                assert await reader.readuntil(b"\0") == b"user\0"
                assert await reader.readuntil(b"\0") == b"mega.nz\0"
                writer.write(b"\0\x5a" + bytes(6))
            counts[kind] += 1
            incoming, upstream = await asyncio.open_connection(HOST, port(target))
            await tunnel(reader, writer, incoming, upstream)
        except (ConnectionError, asyncio.IncompleteReadError):
            pass
        finally:
            if upstream:
                await close(upstream)
            await close(writer)

    async with AsyncExitStack() as stack:
        target = await stack.enter_async_context(await asyncio.start_server(
            lambda r, w: checked(origin, r, w), HOST, 0, ssl=tls))
        ports = [str(port(target))]
        kinds = ["http", "socks5h", "https", "socks4a"]
        for kind in kinds:
            server = await stack.enter_async_context(await asyncio.start_server(
                lambda r, w, k=kind: checked(serve, k, r, w), HOST, 0, ssl=tls if kind == "https" else None))
            ports.append(str(port(server)))
        # Keep child management independent of the socket loop. A Windows
        # selector loop handles sockets but does not support subprocess pipes.
        process = await asyncio.to_thread(
            subprocess.run, [sys.argv[1], "--general-proxy", *ports], timeout=process_timeout(35),
            env=dict(os.environ, MB2_TEST_PROXY_CA=str(ca), NO_PROXY="*", no_proxy="*"))
        if failures:
            raise failures[0]
        assert process.returncode == 0, (process.returncode, counts)
        assert all(counts[kind] == 2 for kind in kinds), counts
        assert counts[b"HEAD"] == 4 and counts[b"POST"] == 4 and counts[b"GET"] == 3, counts


with tempfile.TemporaryDirectory() as temp:
    if sys.platform == "win32":
        # Proactor can leave Server.wait_closed() pending after a TLS peer
        # resets its socket during shutdown (WinError 10054).
        with closing(asyncio.SelectorEventLoop()) as loop:
            loop.run_until_complete(run(Path(temp)))
            loop.run_until_complete(loop.shutdown_default_executor())
    else:
        asyncio.run(run(Path(temp)))
