"""Focused local checks. Release builds keep their independent full validation."""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
LAYERS = {
    "docs": (),
    "text": (),
    "ui": ("mb2_desktop_smoke",),
    "uploads": ("mb2_desktop_smoke", "mb2_slot_budget", "mb2_history_smoke", "mb2_account_smoke"),
    "network": (),
    "stress": ("mb2_slot_budget", "mb2_smartproxy_smoke", "mb2_history_smoke", "mb2_desktop_smoke"),
    "full": (),
}
PATTERNS = {
    "ui": r"desktop\.(smoke|i18n\.es|tray|catalogs|profile_backup|translation_profile)",
    "uploads": r"desktop\.queue\.native|core\.slot_budget|sdk\.account|persistence\.history",
    "network": (r"(smartproxy|sdk|core|megacrypter)\..*|"
                r"desktop\.(download\.waits|proxy_list|general_proxy|legacy_file|streaming|dlc|automation|release)"),
    "stress": r"desktop\.split\.stress|core\.slot_budget|smartproxy\.policy|persistence\.history",
    "full": ".*",
}


def classify(path):
    path = path.lower()
    if path in {"tests/desktop/split_stress.hpp", "tests/mega/slot_budget.cpp",
                "tests/smartproxy/route_policy_smoke.cpp", "tests/persistence/history_smoke.cpp"}:
        return {"stress"}
    if path.endswith(".md"):
        return {"docs"}
    if path.startswith("src/ui/i18n/") and path.endswith(".ts"):
        return {"text"}
    if path.startswith("src/ui/") and path.endswith(".qml"):
        layers = {"ui"}
        if any(key in path for key in ("account", "upload", "queue", "main.")):
            layers.add("uploads")
        if any(key in path for key in ("proxy", "download", "queue", "main.")):
            layers.add("network")
        if "automation" in path:
            return {"full"}
        return layers
    if path.startswith("src/ui/upload") and path.endswith((".cpp", ".hpp")):
        return {"uploads", "ui"}
    if path.startswith(("src/smartproxy/", "tests/smartproxy/")):
        return {"network"}
    return {"full"}


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, encoding="utf-8").split("\0")


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=(
        "Example: python scripts/check.py --base HEAD~1 --build-dir build. "
        "Use the configured build's compiler environment. Docs check Git whitespace, "
        "text validates all catalogs, ui runs desktop smoke and Spanish UI, "
        "uploads requires native vault tests, network covers SDK and proxy tests."))
    parser.add_argument("--profile", choices=["auto", *LAYERS], default="auto")
    parser.add_argument("--base", default="HEAD", help="Compare the working tree against this revision")
    parser.add_argument("--build-dir", type=Path, default=Path("build"))
    parser.add_argument("--dry-run", action="store_true")
    args = parser.parse_args()
    base = git("rev-parse", "--verify", "--end-of-options", args.base + "^{commit}")[0].strip()
    layers = {args.profile}
    if args.profile == "auto":
        paths = git("diff", "--no-renames", "--name-only", "-z", base, "--")
        paths += git("ls-files", "-z", "--others", "--exclude-standard")
        layers = set().union(*(classify(p) for p in paths if p))
        if not layers:
            parser.error("No changes. Provide --base or --profile.")
        if "full" in layers:
            layers = {"full"}
    print("Checks:", ", ".join(sorted(layers)), flush=True)
    if args.dry_run:
        return
    subprocess.run(["git", "diff", "--check", base, "--"], cwd=ROOT, check=True)
    if "text" in layers:
        subprocess.run([sys.executable, "-B", ROOT / "tests/desktop/catalogs.py"], check=True)
    selected = layers & PATTERNS.keys()
    if not selected:
        return
    build = args.build_dir.resolve()
    cache = build / "CMakeCache.txt"
    if not cache.exists() or not any(
        line.startswith("CMAKE_HOME_DIRECTORY:INTERNAL=") and Path(line.split("=", 1)[1]).resolve() == ROOT
        for line in cache.read_text(encoding="utf-8").splitlines()
    ):
        parser.error("Specify --build-dir for a configured test build of this checkout.")
    targets = sorted({target for layer in selected for target in LAYERS[layer]})
    command = ["cmake", "--build", build, "--config", "Release"]
    if targets and not selected.intersection({"network", "full"}):
        command.extend(["--target", *targets])
    subprocess.run(command, check=True)
    regex = "^(" + "|".join(PATTERNS[key] for key in sorted(selected)) + ")$"
    ctest = ["ctest", "--test-dir", build, "-C", "Release", "-R", regex]
    tests = json.loads(subprocess.check_output([*ctest, "--show-only=json-v1"]))["tests"]
    names = {t["name"] for t in tests}
    required = set()
    if "stress" in selected:
        required.update(("desktop.split.stress", "core.slot_budget", "smartproxy.policy", "persistence.history"))
    if "uploads" in selected:
        required.update(PATTERNS["uploads"].replace("\\", "").split("|"))
    if "ui" in selected:
        required.update(("desktop.smoke", "desktop.i18n.es", "desktop.tray", "desktop.catalogs", "desktop.translation_profile", "desktop.profile_backup"))
    if "network" in selected:
        required.update(("smartproxy.policy", "sdk.download_ranges", "megacrypter.protocol", "desktop.legacy_file"))
    if required - names:
        parser.error("Missing configured tests: " + ", ".join(sorted(required - names)))
    env = os.environ.copy()
    env.setdefault("QT_QPA_PLATFORM", "offscreen")
    result = subprocess.run([*ctest, "--no-tests=error", "--output-on-failure"],
                            env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    print(result.stdout, end="")
    if result.returncode or re.search(r"\*+Skipped|\(Skipped\)|Not Run", result.stdout):
        sys.exit(result.returncode or 1)


if __name__ == "__main__":
    main()
