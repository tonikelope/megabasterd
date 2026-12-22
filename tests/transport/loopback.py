"""TLS origin and authenticated proxy fixtures bound to ephemeral loopback ports."""

import asyncio
import base64
from collections.abc import Callable
from contextlib import suppress
from dataclasses import dataclass, field
import hmac
import os
from pathlib import Path
import ssl
import subprocess
import time

from process_budget import process_timeout


HOST = "127.0.0.1"
LOOPBACK_NAME = "localhost"
PAYLOAD = bytes(range(256)) * 1024
HEADER_END = b"\r\n\r\n"


def tls_context(openssl: str, folder: Path, *, name: str = "origin",
                san: str = f"IP:{HOST}") -> tuple[ssl.SSLContext, Path]:
    cert = folder / f"{name}.pem"
    key = folder / f"{name}.key"
    subprocess.run(
        [
            openssl, "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-sha256",
            "-days", "1", "-subj", "/CN=MegaBasterd 2 loopback fixture",
            "-addext", f"subjectAltName={san}", "-keyout", str(key), "-out", str(cert),
        ],
        # Keep the system openssl CLI paired with its own libcrypto during Linux builds.
        env={k: v for k, v in os.environ.items() if k != 'LD_LIBRARY_PATH'},
        check=True,
        capture_output=True,
        timeout=process_timeout(15),
    )
    # On WSL, resynchronization with the host can move UTC backwards by
    # just over a second after OpenSSL sets notBefore. Age only the local
    # test certificate. Keep the client's normal TLS checks enabled.
    if hasattr(os, "uname") and "microsoft" in os.uname().release.lower():
        issued = time.time()
        deadline = time.monotonic() + 6
        while time.time() < issued + 2 and time.monotonic() < deadline:
            time.sleep(0.05)
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(cert, key)
    return context, cert


def port(server: asyncio.AbstractServer) -> int:
    return server.sockets[0].getsockname()[1]


async def close(writer: asyncio.StreamWriter) -> None:
    writer.close()
    with suppress(ConnectionError, TimeoutError, ssl.SSLError):
        await asyncio.wait_for(writer.wait_closed(), 2)


async def pump(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
    while data := await reader.read(16 * 1024):
        writer.write(data)
        await writer.drain()


async def tunnel(client: asyncio.StreamReader, response: asyncio.StreamWriter,
                 origin: asyncio.StreamReader, origin_writer: asyncio.StreamWriter) -> None:
    pipes = (asyncio.create_task(pump(client, origin_writer)),
             asyncio.create_task(pump(origin, response)))
    try:
        await asyncio.wait(pipes, return_when=asyncio.FIRST_COMPLETED)
    finally:
        for pipe in pipes:
            pipe.cancel()
        await asyncio.gather(*pipes, return_exceptions=True)


@dataclass
class Proxy:
    username: str
    password: str
    origin_port: int
    accepted: int = 0
    rejected: int = 0
    active: int = 0
    idle: asyncio.Event = field(default_factory=asyncio.Event)
    on_tunnel: Callable[[int], None] | None = None

    async def serve(self, client: asyncio.StreamReader, response: asyncio.StreamWriter) -> None:
        self.active += 1
        self.idle.clear()
        origin_writer = None
        try:
            headers = await asyncio.wait_for(client.readuntil(HEADER_END), 4)
            request, *fields = headers.split(b"\r\n")
            authority = f"{HOST}:{self.origin_port}".encode("ascii")
            if request != b"CONNECT " + authority + b" HTTP/1.1":
                response.write(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")
                await response.drain()
                return
            auth = [value.strip() for header in fields for name, _, value in [header.partition(b":")]
                    if name.lower() == b"proxy-authorization"]
            expected = b"Basic " + base64.b64encode(f"{self.username}:{self.password}".encode("ascii"))
            if len(auth) != 1 or not hmac.compare_digest(auth[0], expected):
                self.rejected += 1
                response.write(
                    b"HTTP/1.1 407 Proxy Authentication Required\r\n"
                    b"Proxy-Authenticate: Basic realm=\"fixture\"\r\nContent-Length: 0\r\n\r\n"
                )
                await response.drain()
                return

            origin, origin_writer = await asyncio.open_connection(HOST, self.origin_port)
            if self.on_tunnel:
                self.on_tunnel(origin_writer.get_extra_info("sockname")[1])
            self.accepted += 1
            response.write(b"HTTP/1.1 200 Connection Established\r\n\r\n")
            await response.drain()
            await tunnel(client, response, origin, origin_writer)
        except (ConnectionError, asyncio.IncompleteReadError, TimeoutError, ssl.SSLError):
            pass
        finally:
            if origin_writer:
                await close(origin_writer)
            await close(response)
            self.active -= 1
            if not self.active:
                self.idle.set()


@dataclass
class Socks5Proxy:
    username: str
    password: str
    origin_port: int
    domains: list[bytes] = field(default_factory=list)
    accepted: int = 0
    rejected: int = 0
    active: int = 0
    idle: asyncio.Event = field(default_factory=asyncio.Event)
    on_tunnel: Callable[[int], None] | None = None

    async def serve(self, client: asyncio.StreamReader, response: asyncio.StreamWriter) -> None:
        self.active += 1
        self.idle.clear()
        origin_writer = None

        async def read(size: int) -> bytes:
            return await asyncio.wait_for(client.readexactly(size), 4)

        async def write(data: bytes) -> None:
            response.write(data)
            await response.drain()

        try:
            version, method_count = await read(2)
            methods = await read(method_count)
            if version != 5 or 2 not in methods:
                self.rejected += 1
                await write(b"\x05\xff")
                return
            await write(b"\x05\x02")

            auth_version, username_size = await read(2)
            username = await read(username_size)
            password_size = (await read(1))[0]
            password = await read(password_size)
            if (auth_version != 1 or not hmac.compare_digest(username, self.username.encode("ascii"))
                    or not hmac.compare_digest(password, self.password.encode("ascii"))):
                self.rejected += 1
                await write(b"\x01\x01")
                return
            await write(b"\x01\x00")

            reply_address = b"\x00\x01\x7f\x00\x00\x01" + self.origin_port.to_bytes(2, "big")
            # Only CONNECT with a domain is allowed. Routing always uses the same fixed local origin.
            if await read(4) != b"\x05\x01\x00\x03":
                self.rejected += 1
                await write(b"\x05\x08" + reply_address)
                return
            domain = await read((await read(1))[0])
            destination_port = int.from_bytes(await read(2), "big")
            self.domains.append(domain)
            if domain != LOOPBACK_NAME.encode("ascii") or destination_port != self.origin_port:
                self.rejected += 1
                await write(b"\x05\x02" + reply_address)
                return

            origin, origin_writer = await asyncio.open_connection(HOST, self.origin_port)
            if self.on_tunnel:
                self.on_tunnel(origin_writer.get_extra_info("sockname")[1])
            self.accepted += 1
            await write(b"\x05\x00" + reply_address)
            await tunnel(client, response, origin, origin_writer)
        except (ConnectionError, asyncio.IncompleteReadError, TimeoutError):
            pass
        finally:
            if origin_writer:
                await close(origin_writer)
            await close(response)
            self.active -= 1
            if not self.active:
                self.idle.set()


@dataclass
class Origin:
    methods: tuple[str, ...] = ("GET",)
    paths: list[str] = field(default_factory=list)
    parallel_paths: set[str] = field(default_factory=set)
    parallel_gate: asyncio.Event = field(default_factory=asyncio.Event)
    cancel_started: asyncio.Event = field(default_factory=asyncio.Event)
    cancel_finished: asyncio.Event = field(default_factory=asyncio.Event)
    leaked_proxy_auth: bool = False

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            request = await asyncio.wait_for(reader.readuntil(HEADER_END), 4)
            method, path, _ = request.split(b"\r\n", 1)[0].decode("ascii").split()
            if method not in self.methods:
                return
            self.paths.append(path)
            self.leaked_proxy_auth |= b"\r\nproxy-authorization:" in request.lower()
            if path in {"/parallel-a", "/parallel-b"}:
                self.parallel_paths.add(path)
                if len(self.parallel_paths) == 2:
                    self.parallel_gate.set()
                await asyncio.wait_for(self.parallel_gate.wait(), 4)

            status = {"/429": "429 Too Many Requests", "/509": "509 Bandwidth Limit Exceeded",
                      "/redirect": "302 Found"}.get(path, "200 OK")
            location = "Location: /after-redirect\r\n" if path == "/redirect" else ""
            writer.write(
                f"HTTP/1.1 {status}\r\nContent-Length: {len(PAYLOAD)}\r\nConnection: close\r\n"
                f"{location}Retry-After: 30\r\n\r\n".encode("ascii")
            )
            writer.write(PAYLOAD[:4096] if path in {"/cancel", "/truncated"} else PAYLOAD)
            await writer.drain()
            if path == "/cancel":
                self.cancel_started.set()
                try:
                    await asyncio.wait_for(reader.read(1), 8)
                finally:
                    self.cancel_finished.set()
        except (ConnectionError, asyncio.IncompleteReadError, TimeoutError, ssl.SSLError):
            pass
        finally:
            await close(writer)
