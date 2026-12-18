"""Compare stock and required-proxy SDK download transport on a local TLS origin."""

import argparse
import asyncio
from collections import Counter
from contextlib import AsyncExitStack
from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import platform
import ssl
from statistics import median
import sys
import tempfile
import time


sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests" / "transport"))
from loopback import (  # noqa: E402
    HEADER_END, HOST, LOOPBACK_NAME, Proxy, Socks5Proxy, close, port, tls_context,
)


MODES = ("stock", "http-connect", "https-connect", "socks5h")
MIB = 1024 * 1024
BLOCK = bytes(range(256)) * 256


@dataclass
class DownloadOrigin:
    payload_bytes: int
    proxy_by_peer: dict[int, str] = field(default_factory=dict)
    observed: dict[tuple[int, int], str] = field(default_factory=dict)
    blocks: list[bytes] = field(init=False)
    ranges: set[tuple[int, int]] = field(init=False)
    all_arrived: asyncio.Event = field(init=False)

    def __post_init__(self) -> None:
        body = BLOCK[8:]
        self.blocks = [offset.to_bytes(8, "big") + body for offset in range(0, self.payload_bytes, len(BLOCK))]

    def begin(self, workers: int) -> list[tuple[int, int]]:
        offsets = [len(self.blocks) * index // workers * len(BLOCK) for index in range(workers + 1)]
        ranges = list(zip(offsets[:-1], offsets[1:]))
        self.proxy_by_peer.clear()
        self.observed.clear()
        self.ranges = set(ranges)
        self.all_arrived = asyncio.Event()
        return ranges

    async def serve(self, reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            request = await asyncio.wait_for(reader.readuntil(HEADER_END), 5)
            method, path, _ = request.split(b"\r\n", 1)[0].split()
            if (method != b"POST" or not path.startswith(b"/benchmark/")
                    or b"\r\nproxy-authorization:" in request.lower()):
                return
            start, end = (int(value) for value in path.removeprefix(b"/benchmark/").split(b"-"))
            range_ = (start, end + 1)
            if range_ not in self.ranges or range_ in self.observed:
                return
            peer_port = writer.get_extra_info("peername")[1]
            self.observed[range_] = self.proxy_by_peer.get(peer_port, "stock")
            if self.observed.keys() == self.ranges:
                self.all_arrived.set()
            await asyncio.wait_for(self.all_arrived.wait(), 10)

            writer.write(
                f"HTTP/1.1 200 OK\r\nContent-Length: {end + 1 - start}\r\nConnection: close\r\n\r\n".encode()
            )
            for block in range(start // len(BLOCK), (end + 1) // len(BLOCK)):
                writer.write(self.blocks[block])
                await writer.drain()
        except (ConnectionError, asyncio.IncompleteReadError, TimeoutError, ValueError, ssl.SSLError):
            pass
        finally:
            await close(writer)


async def sample(probe: Path, mode: str, origin_port: int, proxy_ports: tuple[int, int],
                 origin_ca: Path, proxy_ca: Path,
                 parallel: int, payload_bytes: int) -> dict:
    environment = os.environ.copy()
    environment.update({"no_proxy": f"{HOST},{LOOPBACK_NAME}", "NO_PROXY": f"{HOST},{LOOPBACK_NAME}"})
    started = time.perf_counter_ns()
    child = await asyncio.create_subprocess_exec(
        str(probe), "--benchmark", mode, str(origin_port), *(str(item) for item in proxy_ports),
        str(origin_ca), str(proxy_ca),
        str(parallel), str(payload_bytes), env=environment,
        stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
    )

    async def collect():
        ready = await child.stdout.readline()
        ready_at = time.perf_counter_ns()
        stdout, stderr = await child.communicate()
        return ready, ready_at, stdout, stderr

    try:
        ready, ready_at, stdout, stderr = await asyncio.wait_for(collect(), 45)
    finally:
        if child.returncode is None:
            child.kill()
            await child.communicate()
    completed = time.perf_counter_ns()
    if child.returncode or ready.strip() != b"ready":
        error = stderr.decode(errors="replace").strip()
        raise RuntimeError(f"{mode} benchmark probe exited with {child.returncode}: {error}")
    native = json.loads(stdout)
    if native["verified_bytes"] != payload_bytes or native["transport_ms"] <= 0:
        raise RuntimeError("The SDK did not verify all benchmark bytes")
    wall_ms = (completed - started) / 1_000_000
    return {
        "mode": mode,
        "parallel": parallel,
        "startup_ms": (ready_at - started) / 1_000_000,
        "wall_ms": wall_ms,
        "transport_mib_s": payload_bytes / MIB * 1000 / native["transport_ms"],
        "end_to_end_mib_s": payload_bytes / MIB * 1000 / wall_ms,
        **native,
    }


async def measure(args: argparse.Namespace, folder: Path) -> list[dict]:
    context, origin_ca = tls_context(args.openssl, folder, san=f"IP:{HOST},DNS:{LOOPBACK_NAME}")
    proxy_context, proxy_ca = tls_context(args.openssl, folder, name="https-proxy")
    origin = DownloadOrigin(args.file_mib * MIB)
    samples = []
    async with AsyncExitStack() as servers:
        listener = await servers.enter_async_context(await asyncio.start_server(
            origin.serve, HOST, 0, ssl=context, ssl_handshake_timeout=3,
        ))
        origin_port = port(listener)
        proxies = {}
        ports_by_label = {}
        proxy_ports = {"stock": (0, 0)}
        for mode in args.modes:
            if mode == "stock":
                continue
            ports = []
            for suffix in ("a", "b"):
                label = f"{mode}-{suffix}"
                proxy_type = Socks5Proxy if mode == "socks5h" else Proxy
                proxy = proxy_type(f"fixture-bench-{suffix}", f"test-route-bench-{suffix}", origin_port,
                                   on_tunnel=lambda peer, assigned=label: origin.proxy_by_peer.update({peer: assigned}))
                tls = {"ssl": proxy_context, "ssl_handshake_timeout": 3} if mode == "https-connect" else {}
                server = await servers.enter_async_context(await asyncio.start_server(proxy.serve, HOST, 0, **tls))
                proxies[label] = proxy
                ports_by_label[label] = port(server)
                ports.append(ports_by_label[label])
            proxy_ports[mode] = (ports[0], ports[1])

        active_proxies = tuple(proxies.values())
        for run in range(args.samples + 1):
            modes = args.modes[run % len(args.modes):] + args.modes[:run % len(args.modes)]
            for parallel in args.parallel[run % len(args.parallel):] + args.parallel[:run % len(args.parallel)]:
                for mode in modes:
                    accepted = Counter({name: proxy.accepted for name, proxy in proxies.items()})
                    ranges = origin.begin(parallel)
                    labels = ["stock" if mode == "stock" else f"{mode}-{'ab'[index % 2]}"
                              for index in range(parallel)]
                    result = await sample(args.probe, mode, origin_port, proxy_ports[mode], origin_ca, proxy_ca,
                                          parallel, origin.payload_bytes)
                    await asyncio.wait_for(
                        asyncio.gather(*(proxy.idle.wait() for proxy in active_proxies if proxy.active)), 5,
                    )
                    expected = Counter(labels) if mode != "stock" else Counter()
                    new_accepted = Counter({name: proxy.accepted for name, proxy in proxies.items()}) - accepted
                    if new_accepted != expected or origin.observed != dict(zip(ranges, labels)):
                        raise RuntimeError(f"The {mode} file ranges did not use the expected fixture routes")
                    if any(proxy.rejected for proxy in active_proxies):
                        raise RuntimeError("An authorized fixture proxy rejected an unexpected request")
                    if run:
                        observed = []
                        for start, end in ranges:
                            label = origin.observed[start, end]
                            observed.append({"start": start, "end_exclusive": end, "route": label,
                                             "proxy_port": ports_by_label.get(label)})
                        samples.append({"sample": run, **result, "ranges": observed})
    return samples


def summarize(samples: list[dict]) -> list[dict]:
    metrics = ("verified_bytes", "startup_ms", "native_setup_ms", "transport_ms", "verification_ms", "wall_ms",
               "transport_mib_s", "end_to_end_mib_s", "cpu_ms", "peak_rss_bytes")
    groups = sorted({(sample["parallel"], sample["mode"]) for sample in samples})
    summary = []
    for parallel, mode in groups:
        batch = [sample for sample in samples if (sample["parallel"], sample["mode"]) == (parallel, mode)]
        medians = {}
        for key in metrics:
            values = [sample[key] for sample in batch if sample[key] is not None]
            medians[key] = median(values) if values else None
        summary.append({"parallel": parallel, "mode": mode, "samples": len(batch), "medians": medians})
    return summary


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--probe", type=Path, required=True, help="provider-profile SDK probe")
    parser.add_argument("--openssl", default="openssl")
    parser.add_argument("--scratch", type=Path)
    parser.add_argument("--output", type=Path, required=True, help="new JSON file for raw samples and medians")
    parser.add_argument("--modes", nargs="+", choices=MODES, default=MODES)
    parser.add_argument("--parallel", nargs="+", type=int, default=(1, 4))
    parser.add_argument("--file-mib", type=int, default=32, help="fixed logical file size for all samples")
    parser.add_argument("--samples", type=int, default=7, help="recorded runs per mode and concurrency")
    args = parser.parse_args()
    if not 1 <= args.samples <= 30 or not 1 <= args.file_mib <= 128:
        parser.error("--samples must be between 1 and 30 and --file-mib between 1 and 128")
    if any(item < 1 or item > 8 for item in args.parallel):
        parser.error("--parallel must be between 1 and 8")
    if len(set(args.modes)) != len(args.modes) or len(set(args.parallel)) != len(args.parallel):
        parser.error("--modes and --parallel must each contain distinct entries")
    if args.output.exists():
        parser.error("--output must select a new file")
    args.probe = args.probe.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="mb2-sdk-transport-bench-", dir=args.scratch) as temp:
        samples = asyncio.run(measure(args, Path(temp)))
    output = {
        "measurement": "sdk-download-transport-loopback",
        "platform": platform.platform(),
        "architecture": platform.machine(),
        "logical_cpus": os.cpu_count(),
        "probe_sha256": hashlib.sha256(args.probe.read_bytes()).hexdigest(),
        "logical_file_mib": args.file_mib,
        "warmups_per_configuration": 1,
        "samples": samples,
        "summary": summarize(samples),
    }
    with args.output.open("x", encoding="utf-8") as report:
        json.dump(output, report, indent=2)
        report.write("\n")
    print(json.dumps(output["summary"], indent=2))


if __name__ == "__main__":
    main()
