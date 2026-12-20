"""Exercise the public-download route provider against authenticated loopback proxies."""

import argparse
import asyncio
from collections import Counter
from contextlib import AsyncExitStack
import os
from pathlib import Path
import socket
import subprocess
import tempfile

from process_budget import process_timeout
from socks4_fixture import socks4_proxy
from loopback import HOST, LOOPBACK_NAME, Origin, Proxy, Socks5Proxy, port, tls_context


async def native_requests(probe: Path, *fixture_args: int | Path) -> None:
    env = os.environ.copy()
    bypass = f"{HOST},{LOOPBACK_NAME}"
    env.update({"no_proxy": bypass, "NO_PROXY": bypass})
    result = await asyncio.to_thread(
        subprocess.run, [str(probe.resolve()), *(str(arg) for arg in fixture_args)],
        env=env, capture_output=True, timeout=process_timeout(45),
    )
    if result.returncode:
        raise RuntimeError(
            f"SDK provider probe failed ({result.returncode}): {result.stderr.decode(errors='replace').strip()}"
        )
    print(result.stdout.decode("ascii").strip())


async def run_probe(probe: Path, openssl: str, folder: Path) -> None:
    context, cert = tls_context(openssl, folder, san=f"IP:{HOST},DNS:{LOOPBACK_NAME}")
    proxy_context, proxy_cert = tls_context(openssl, folder, name="https-proxy")
    mismatched_context, mismatched_cert = tls_context(
        openssl, folder, name="mismatched-proxy", san=f"DNS:{LOOPBACK_NAME}"
    )
    origin = Origin(methods=("POST",))
    async with AsyncExitStack() as servers:
        origin_server = await servers.enter_async_context(await asyncio.start_server(
            origin.serve, HOST, 0, ssl=context, ssl_handshake_timeout=3
        ))
        origin_port = port(origin_server)
        four = servers.enter_context(socks4_proxy(origin_port))
        first = Proxy("fixture-a", "test-route-a", origin_port)
        second = Proxy("fixture-b", "test-route-b", origin_port)
        https = Proxy("fixture-https", "test-route-https", origin_port)
        mismatched = Proxy("fixture-https", "test-route-https", origin_port)
        socks = Socks5Proxy("fixture-socks", "test-route-socks", origin_port)
        proxies = (first, second, https, mismatched, socks)
        first_server = await servers.enter_async_context(await asyncio.start_server(first.serve, HOST, 0))
        second_server = await servers.enter_async_context(await asyncio.start_server(second.serve, HOST, 0))
        https_server = await servers.enter_async_context(await asyncio.start_server(
            https.serve, HOST, 0, ssl=proxy_context, ssl_handshake_timeout=3,
        ))
        mismatched_server = await servers.enter_async_context(await asyncio.start_server(
            mismatched.serve, HOST, 0, ssl=mismatched_context, ssl_handshake_timeout=3,
        ))
        socks_server = await servers.enter_async_context(await asyncio.start_server(socks.serve, HOST, 0))
        with socket.socket() as unavailable_proxy:
            unavailable_proxy.bind((HOST, 0))
            try:
                await native_requests(
                    probe, origin_port, port(first_server), port(second_server),
                    unavailable_proxy.getsockname()[1], cert,
                    port(https_server), proxy_cert, port(mismatched_server), mismatched_cert,
                    port(socks_server), four.server_address[1],
                )
            except RuntimeError as error:
                raise RuntimeError(
                    f"{error}\nOrigin requests: {origin.paths}. "
                    f"Accepted tunnels (HTTP A/B, HTTPS, mismatched HTTPS, SOCKS): "
                    f"{first.accepted}, {second.accepted}, {https.accepted}, {mismatched.accepted}, {socks.accepted}."
                ) from None
        await asyncio.wait_for(origin.cancel_finished.wait(), 4)
        await asyncio.wait_for(asyncio.gather(*(proxy.idle.wait() for proxy in proxies if proxy.active)), 4)

    if four.modes != ["4", "4a"]:
        raise RuntimeError(f"Unexpected SOCKS4 routes: {four.modes}")
    expected_paths = Counter(["/stock", "/parallel-a", "/parallel-b", "/https-proxy", "/socks5h-proxy",
                              "/socks4-proxy", "/socks4a-proxy",
                              "/429", "/509", "/redirect", "/truncated", "/after-truncated", "/cancel", "/cancel"])
    if Counter(origin.paths) != expected_paths:
        raise RuntimeError(f"Unexpected requests reached the TLS origin: {origin.paths}")
    if not origin.parallel_gate.is_set() or origin.leaked_proxy_auth:
        raise RuntimeError("Parallel or authentication isolation check failed")
    if (first.accepted, second.accepted, first.rejected, second.rejected) != (7, 3, 1, 0):
        raise RuntimeError("Unexpected proxy use, retry or route fallback")
    if (https.accepted, https.rejected, mismatched.accepted, mismatched.rejected) != (1, 0, 0, 0):
        raise RuntimeError("HTTPS proxy TLS failures reached CONNECT or caused route fallback")
    if (socks.accepted, socks.rejected, socks.domains) != (1, 0, [LOOPBACK_NAME.encode("ascii")]):
        raise RuntimeError("The SOCKS proxy did not resolve exactly one authorized domain request")
    if any(proxy.active for proxy in proxies):
        raise RuntimeError("SDK cancellation or shutdown left a proxy tunnel live")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True, help="compiled SDK provider probe executable")
    parser.add_argument("--openssl", default="openssl", help="OpenSSL executable for an ephemeral certificate")
    parser.add_argument("--scratch", type=Path, help="directory in which to create temporary fixture files")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mb2-sdk-provider-", dir=args.scratch) as temp:
        asyncio.run(run_probe(args.probe, args.openssl, Path(temp)))


if __name__ == "__main__":
    main()
