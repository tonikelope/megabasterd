"""Exercise the SDK's CurlHttpIO against the controlled SmartProxy fixtures."""

import argparse
import asyncio
from collections import Counter
import os
from pathlib import Path
import socket
import tempfile

from process_budget import process_timeout
from loopback import HOST, Origin, Proxy, port, tls_context


async def run_probe(probe: Path, openssl: str, folder: Path) -> None:
    context, cert = tls_context(openssl, folder)
    origin = Origin()
    origin_server = await asyncio.start_server(
        origin.serve, HOST, 0, ssl=context, ssl_handshake_timeout=3
    )
    async with origin_server:
        origin_port = port(origin_server)
        first = Proxy("fixture-a", "test-route-a", origin_port)
        second = Proxy("fixture-b", "test-route-b", origin_port)
        first_server = await asyncio.start_server(first.serve, HOST, 0)
        async with first_server:
            second_server = await asyncio.start_server(second.serve, HOST, 0)
            async with second_server:
                with socket.socket() as unavailable_proxy:
                    unavailable_proxy.bind((HOST, 0))
                    try:
                        await native_requests(
                            probe, origin_port, port(first_server), port(second_server),
                            unavailable_proxy.getsockname()[1], cert,
                        )
                    except RuntimeError as error:
                        raise RuntimeError(
                            f"{error}\nOrigin requests: {origin.paths}. "
                            f"Accepted tunnels: {first.accepted}, {second.accepted}."
                        ) from None
                await asyncio.wait_for(origin.cancel_finished.wait(), 4)
                await asyncio.wait_for(asyncio.gather(first.idle.wait(), second.idle.wait()), 4)

    expected_paths = Counter(["/parallel-a", "/parallel-b", "/429", "/509", "/truncated",
                              "/after-truncated", "/cancel"])
    if Counter(origin.paths) != expected_paths:
        raise RuntimeError(f"Unexpected requests reached the TLS origin: {origin.paths}")
    if not origin.parallel_gate.is_set() or origin.leaked_proxy_auth:
        raise RuntimeError("Parallel or authentication isolation check failed")
    if (first.accepted, second.accepted, first.rejected, second.rejected) != (6, 2, 1, 0):
        raise RuntimeError("Unexpected proxy use, retry or route fallback")
    if first.active or second.active:
        raise RuntimeError("SDK shutdown left a proxy tunnel live")


async def native_requests(probe: Path, origin: int, first: int, second: int, dead: int, cert: Path) -> None:
    env = os.environ.copy()
    env.update({"no_proxy": HOST, "NO_PROXY": HOST})
    child = await asyncio.create_subprocess_exec(
        str(probe.resolve()), str(origin), str(first), str(second), str(dead), str(cert),
        env=env, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
    )
    try:
        stdout, stderr = await asyncio.wait_for(child.communicate(), process_timeout(45))
    finally:
        if child.returncode is None:
            child.kill()
            await child.communicate()
    if child.returncode:
        raise RuntimeError(f"SDK transport probe failed ({child.returncode}): {stderr.decode(errors='replace').strip()}")
    print(stdout.decode("ascii").strip())


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True, help="compiled SDK probe executable")
    parser.add_argument("--openssl", default="openssl", help="OpenSSL executable for an ephemeral certificate")
    parser.add_argument("--scratch", type=Path, help="directory in which to create temporary fixture files")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mb2-sdk-transport-", dir=args.scratch) as temp:
        asyncio.run(run_probe(args.probe, args.openssl, Path(temp)))


if __name__ == "__main__":
    main()
