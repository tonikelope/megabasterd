"""Run curl's parallel easy handles against a TLS origin and two loopback proxies."""

import argparse
import asyncio
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import socket
import tempfile

from loopback import HOST, PAYLOAD, Origin, Proxy, port, tls_context


@dataclass(frozen=True)
class Route:
    proxy_port: int
    credentials: str


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def request(
    origin: int, path: str, output: Path, ca: Path | None, route: Route | None
) -> list[str]:
    args = [
        "--silent", "--show-error", "--fail", "--retry", "0", "--max-time", "8",
        "--connect-timeout", "3", "--proto", "=https", "--output", str(output),
        "--write-out", "%{url_effective}\t%{remote_port}\t%{http_connect}\t%{http_code}\t%{size_download}\t%{time_total}\\n",
    ]
    if ca is not None:
        args.extend(["--cacert", str(ca)])
    if route is None:
        args.extend(["--proxy", "", "--noproxy", "*"])
    else:
        args.extend([
            "--proxy", f"http://{HOST}:{route.proxy_port}", "--noproxy", "",
            "--proxy-basic", "--proxy-user", route.credentials,
        ])
    args.append(f"https://{HOST}:{origin}{path}")
    return args


async def start(curl: str, *args: str) -> asyncio.subprocess.Process:
    env = os.environ.copy()
    env.update({"no_proxy": HOST, "NO_PROXY": HOST})
    return await asyncio.create_subprocess_exec(
        curl, "--disable", *args, env=env, stdout=asyncio.subprocess.PIPE,
        stderr=asyncio.subprocess.PIPE,
    )


async def run(curl: str, *args: str) -> tuple[int, list[dict]]:
    process = await start(curl, *args)
    try:
        stdout, _ = await asyncio.wait_for(process.communicate(), 12)
    finally:
        if process.returncode is None:
            process.kill()
            await process.communicate()
    responses = []
    for line in stdout.decode("ascii").splitlines():
        url, remote, tunnel, status, size, seconds = line.split("\t")
        responses.append({
            "url_effective": url, "remote_port": int(remote or "0"), "http_connect": int(tunnel),
            "http_code": int(status), "size_download": int(size), "time_total": float(seconds),
        })
    return process.returncode, responses


async def verify(curl: str, openssl: str, folder: Path) -> dict:
    context, cert = tls_context(openssl, folder)
    origin = Origin()
    origin_server = await asyncio.start_server(
        origin.serve, HOST, 0, ssl=context, ssl_handshake_timeout=3
    )
    origin_port = port(origin_server)
    proxy_a = Proxy("fixture-a", "test-route-a", origin_port)
    proxy_b = Proxy("fixture-b", "test-route-b", origin_port)
    report = {}
    async with origin_server:
        proxy_a_server = await asyncio.start_server(proxy_a.serve, HOST, 0)
        async with proxy_a_server:
            proxy_b_server = await asyncio.start_server(proxy_b.serve, HOST, 0)
            async with proxy_b_server:
                route_a = Route(port(proxy_a_server), f"{proxy_a.username}:{proxy_a.password}")
                route_b = Route(port(proxy_b_server), f"{proxy_b.username}:{proxy_b.password}")

                async def single(path: str, route: Route | None, ca: Path | None = cert) -> tuple[int, dict]:
                    result, responses = await run(
                        curl, *request(origin_port, path, folder / "single.bin", ca, route)
                    )
                    require(len(responses) == 1, f"Expected one curl transfer result for {path}")
                    return result, responses[0]

                baseline, details = await single("/direct", None)
                require(baseline == 0 and details["remote_port"] == origin_port, "Direct control did not reach the origin")
                digest = hashlib.sha256(PAYLOAD).hexdigest()
                require(hashlib.sha256((folder / "single.bin").read_bytes()).hexdigest() == digest, "Direct control body mismatch")

                routes = [("/parallel-a", route_a, folder / "a.bin"), ("/parallel-b", route_b, folder / "b.bin")]
                code, details = await run(
                    curl, "--parallel", "--parallel-max", "2", "--parallel-immediate",
                    *request(origin_port, routes[0][0], routes[0][2], cert, routes[0][1]), "--next",
                    *request(origin_port, routes[1][0], routes[1][2], cert, routes[1][1]),
                )
                require(code == 0 and len(details) == 2, "Parallel authenticated transfers did not both succeed")
                require(origin.parallel_gate.is_set(), "The request bodies were not served concurrently")
                require((proxy_a.accepted, proxy_b.accepted) == (1, 1), "Expected one tunnel per proxy")
                for path, route, body in routes:
                    [response] = [entry for entry in details if entry["url_effective"].endswith(path)]
                    require(response["remote_port"] == route.proxy_port, f"Wrong route for {path}")
                    require(response["http_connect"] == 200 and response["http_code"] == 200, f"Wrong status for {path}")
                    require(hashlib.sha256(body.read_bytes()).hexdigest() == digest, f"Payload mismatch for {path}")
                report["parallel_bytes_per_transfer"] = len(PAYLOAD)
                report["parallel_seconds_per_transfer"] = sorted(entry["time_total"] for entry in details)
                report["sha256"] = digest

                code, details = await single("/wrong-proxy-auth", Route(route_a.proxy_port, route_b.credentials))
                require(code != 0 and details["http_connect"] == 407 and proxy_a.rejected == 1,
                        "Credentials for the other proxy were accepted")
                code, details = await single("/untrusted-origin", route_a, ca=None)
                require(code == 60 and details["http_connect"] == 200, "Untrusted TLS origin did not fail after CONNECT")
                with socket.socket() as closed_proxy:
                    closed_proxy.bind((HOST, 0))
                    code, _ = await single("/broken-route", Route(closed_proxy.getsockname()[1], route_a.credentials))
                    require(code == 7, "An unavailable required proxy did not fail as a connection error")
                require(all(path not in origin.paths for path in ("/wrong-proxy-auth", "/untrusted-origin", "/broken-route")),
                        "A failed proxy or TLS request reached the origin")

                for status in (429, 509):
                    counts = proxy_a.accepted, proxy_b.accepted
                    code, details = await single(f"/{status}", route_a)
                    require(code == 22 and details["http_code"] == status, f"Lost origin HTTP {status}")
                    require((proxy_a.accepted, proxy_b.accepted) == (counts[0] + 1, counts[1]),
                            f"Unexpected retry or alternate route after origin HTTP {status}")

                code, details = await single("/truncated", route_a)
                require(code == 18 and int(details["size_download"]) == 4096, "A short body was treated as successful")
                code, _ = await single("/after-truncated", route_a)
                require(code == 0 and hashlib.sha256((folder / "single.bin").read_bytes()).hexdigest() == digest,
                        "Recovery after truncation did not return intact bytes")

                cancel = await start(curl, *request(origin_port, "/cancel", folder / "cancel.bin", cert, route_b))
                try:
                    await asyncio.wait_for(origin.cancel_started.wait(), 4)
                finally:
                    if cancel.returncode is None:
                        cancel.kill()
                    await asyncio.wait_for(cancel.communicate(), 4)
                await asyncio.wait_for(origin.cancel_finished.wait(), 4)
                await asyncio.wait_for(asyncio.gather(proxy_a.idle.wait(), proxy_b.idle.wait()), 4)
                require(cancel.returncode != 0 and proxy_a.active == 0 and proxy_b.active == 0,
                        "Cancelled transfer left a proxy tunnel live")
                require(not origin.leaked_proxy_auth, "Proxy authentication reached the TLS origin")
                report["proxy_tunnels"] = [proxy_a.accepted, proxy_b.accepted]
                report["origin_requests"] = len(origin.paths)
    return report


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--curl", default="curl", help="curl executable with parallel support and a TLS backend")
    parser.add_argument("--openssl", default="openssl", help="OpenSSL executable to generate an ephemeral fixture")
    parser.add_argument("--scratch", type=Path, help="directory in which to create temporary fixture files")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="mb2-transport-", dir=args.scratch) as temp:
        print(json.dumps(asyncio.run(verify(args.curl, args.openssl, Path(temp))), indent=2))


if __name__ == "__main__":
    main()
