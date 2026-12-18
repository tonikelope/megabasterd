"""Measure SDK probe process startup and shutdown with a rejected local link."""

import argparse
import json
import math
import os
from pathlib import Path
import platform
import statistics
import subprocess
import time


def sample(probe: Path, environment: dict[str, str]) -> float:
    started = time.perf_counter_ns()
    result = subprocess.run(
        [probe, "inspect"], input=b"https://mega.nz/file/?\n", env=environment,
        capture_output=True, timeout=10, check=False,
    )
    elapsed_ms = (time.perf_counter_ns() - started) / 1_000_000
    if result.returncode != 1 or result.stderr.strip() != b"MEGA SDK error -2" or result.stdout:
        raise RuntimeError("The SDK did not return the expected offline result")
    return elapsed_ms


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("--samples", type=int, default=25)
    args = parser.parse_args()
    if not 1 <= args.samples <= 1000:
        parser.error("--samples must be between 1 and 1000")
    probe = args.probe.resolve(strict=True)
    environment = os.environ.copy()
    environment.pop("MB2_MEGA_APP_KEY", None)

    sample(probe, environment)
    measurements = sorted(sample(probe, environment) for _ in range(args.samples))
    p95_index = math.ceil(0.95 * len(measurements)) - 1
    print(json.dumps({
        "platform": platform.system(),
        "architecture": platform.machine(),
        "samples": len(measurements),
        "minimum_ms": round(measurements[0], 2),
        "median_ms": round(statistics.median(measurements), 2),
        "p95_ms": round(measurements[p95_index], 2),
        "maximum_ms": round(measurements[-1], 2),
    }, indent=2))


if __name__ == "__main__":
    main()
