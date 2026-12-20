#!/usr/bin/env bash
# Build the native Linux desktop client and run only local tests.
set -euo pipefail

[[ $(uname -s)/$(uname -m) == Linux/x86_64 ]] || { echo "Expected Linux x86_64." >&2; exit 1; }
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
cd "$root"
work=${MB2_WORK_DIR:-"$root/out/linux"}
jobs=${MB2_JOBS:-4}
vault=${MB2_TEST_NATIVE_CREDENTIAL_VAULT:-OFF}
[[ $jobs =~ ^[1-9][0-9]*$ && $vault =~ ^(ON|OFF)$ ]] || { echo "Invalid job count or vault option." >&2; exit 1; }
# Only manage system packages on the supported desktop build host.
if [[ -r /etc/os-release ]]; then
    . /etc/os-release
    if [[ ${ID:-} == ubuntu && ${VERSION_ID:-} == 24.04 ]]; then
        packages=(
            build-essential git curl ca-certificates zip unzip tar xz-utils python3
            python3-venv pkg-config autoconf automake autoconf-archive libtool
            libtool-bin autopoint gettext bison flex gperf libsecret-1-dev libgl-dev
            libopengl-dev libegl-dev libglu1-mesa-dev libfontconfig1-dev
            libxkbcommon-dev libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4
            libxcb-keysyms1 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 libxcb-image0
            libxcb-render-util0 libxi-dev libxrender-dev libxext-dev libx11-dev
            libwayland-client0 libwayland-cursor0 libwayland-egl1 libdbus-1-3
            libssl-dev libgl1 libglx0 libgtk-3-0t64 libgssapi-krb5-2 libx11-xcb1 libxcb-randr0 libxcb-shm0 libxcb-sync1
            libxcb-xfixes0 libxcb-render0 fonts-dejavu-core libasound2t64 libpulse0 libva-drm2 nasm
        )
        missing=()
        for package in "${packages[@]}"; do
            [[ $(dpkg-query -W -f='${db:Status-Status}' "$package" 2>/dev/null) == installed ]] || missing+=("$package")
        done
        if (( ${#missing[@]} )); then
            echo "Installing missing Ubuntu build dependencies: ${missing[*]}"
            if (( EUID == 0 )); then
                echo "Run the desktop build as a regular user with sudo access." >&2
                exit 1
            fi
            sudo apt-get update
            sudo apt-get install -y --no-remove "${missing[@]}"
        fi
    fi
fi
for tool in git python3 g++ pkg-config autoconf automake libtoolize curl unzip zip readelf ldd nasm; do
    command -v "$tool" >/dev/null || { echo "Missing $tool. See docs/build.md." >&2; exit 1; }
done
mkdir -p "$work"
work=$(cd "$work" && pwd -P)
[[ -x "$work/venv/bin/python" ]] || python3 -m venv "$work/venv"
export PATH="$work/venv/bin:$PATH"
export PIP_DISABLE_PIP_VERSION_CHECK=1
python -m pip install --disable-pip-version-check --quiet cmake==3.31.6 ninja==1.13.2 aqtinstall==3.3.0 pycryptodome==3.23.0

qt="$work/qt/6.10.1/gcc_64"
if [[ ! -x "$qt/bin/qmake" || ! -f "$qt/lib/libicui18n.so.73" ||
      ! -x "$qt/bin/lrelease" || ! -d "$qt/qml/QtQuick/Controls" ||
      ! -f "$qt/plugins/platforms/libqwayland.so" || ! -f "$qt/plugins/imageformats/libqsvg.so" ]]; then
    (cd "$work" && python -m aqt install-qt linux desktop 6.10.1 linux_gcc_64 -O "$work/qt" \
        --archives icu qtbase qtdeclarative qtsvg qttools qttranslations qtwayland)
fi
export PATH="$qt/bin:$PATH"
system_libs=${LD_LIBRARY_PATH:-}
export LD_LIBRARY_PATH="$qt/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
[[ $("$qt/bin/qmake" -query QT_VERSION) == 6.10.1 ]] || { echo "Incomplete Qt kit." >&2; exit 1; }

export VCPKG_ROOT="$work/vcpkg" VCPKG_DISABLE_METRICS=1 VCPKG_MAX_CONCURRENCY="$jobs"
cmake -DMB2_DEPENDENCIES_DIR="$work" -P cmake/FetchDependencies.cmake
for patch in "$root"/third_party/mega-sdk/{000[2-9],001[0123]}-*.patch; do
    if ! git -C "$work/sdk" apply --reverse --check "$patch" 2>/dev/null; then
        git -C "$work/sdk" apply --check "$patch"
        git -C "$work/sdk" apply "$patch"
    fi
done
[[ -x "$VCPKG_ROOT/vcpkg" ]] || "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

build="$work/build"
deps="$build/vcpkg_installed/x64-linux-dynamic"
export PKG_CONFIG_PATH="$deps/lib/pkgconfig:$deps/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake --preset release -B "$build" -DVCPKG_ROOT="$VCPKG_ROOT" -DMB2_SDK_SOURCE="$work/sdk" \
    -DVCPKG_TARGET_TRIPLET=x64-linux-dynamic -DMB2_BUILD_DESKTOP=ON \
    -DMB2_EXTERNAL_QT=ON -DCMAKE_PREFIX_PATH="$qt" \
    -DMB2_ENABLE_SDK_ROUTE_PROVIDER=ON -DMB2_TEST_MEGACRYPTER=ON \
    -DMB2_TEST_NATIVE_CREDENTIAL_VAULT="$vault" -DPython3_EXECUTABLE="$work/venv/bin/python"
cmake --build "$build" --parallel "$jobs"
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QML_IMPORT_PATH="$qt/qml"
export LD_LIBRARY_PATH="$deps/lib:$LD_LIBRARY_PATH"
python - "$build/tests.xml" "$vault" <<'PY'
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

report = Path(sys.argv[1])
env = os.environ.copy()
with tempfile.TemporaryDirectory(dir=report.parent, prefix="ui-check-") as captures:
    # The extended UI flow imports synthetic accounts and needs the keyring.
    if sys.argv[2] == "ON":
        env["MB2_DESKTOP_CAPTURE_DIR"] = captures
    subprocess.run(["ctest", "--test-dir", report.parent, "--output-on-failure",
                    "--no-tests=error", "--output-junit", report], env=env, check=True)
suite = ET.parse(report)
expected = {"desktop.profile_backup", "desktop.legacy_file", "desktop.smoke", "desktop.i18n.es", "desktop.catalogs", "desktop.download.waits", "megacrypter.protocol"}
if sys.argv[2] == "ON":
    expected.update({"desktop.queue.native", "platform.credentials.native"})
missing = expected.difference(t.get("name") for t in suite.iter("testcase") if t.get("status") == "run")
if missing or list(suite.iter("skipped")):
    raise SystemExit(f"Missing or skipped tests {sorted(missing)}. See {sys.argv[1]}")
PY
python -I -B "$root/scripts/package_linux.py" "$work" "$system_libs"
