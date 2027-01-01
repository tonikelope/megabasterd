#!/usr/bin/env bash
# Build, test and package a native macOS app with a local ad hoc signature.
set -euo pipefail

[[ $(uname -s) == Darwin ]] || { echo "Run on macOS 14 or later." >&2; exit 1; }
os=$(sw_vers -productVersion)
[[ ${os%%.*} -ge 14 ]] || { echo "macOS 14 or later is required." >&2; exit 1; }
if [[ $(sysctl -in sysctl.proc_translated 2>/dev/null || true) == 1 ]]; then
    echo "Reopen Terminal without Rosetta and run the script again." >&2
    exit 1
fi
arch=$(uname -m)
case "$arch" in
    arm64) triplet=arm64-osx ;;
    x86_64) triplet=x64-osx ;;
    *) echo "Unsupported Mac architecture: $arch" >&2; exit 1 ;;
esac
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
cd "$root"
source "$root/scripts/desktop_build.sh"
prepare_desktop_environment macos
work=${MB2_WORK_DIR:-"$root/out/macos-$arch"}
jobs=${MB2_JOBS:-4}
case "${MB2_LOGIN_KEYCHAIN:-OFF}" in
    ON) variant="-login-keychain" ;;
    OFF) variant="" ;;
    *) echo "MB2_LOGIN_KEYCHAIN must be ON or OFF." >&2; exit 1 ;;
esac
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo "Invalid job count." >&2; exit 1; }
# The official Homebrew installer also provisions Apple's Command Line Tools.
prefix=/usr/local
if [[ $arch == arm64 ]]; then prefix=/opt/homebrew; fi
brew="$prefix/bin/brew"
if [[ ! -x $brew ]]; then
    echo "Installing Homebrew and Apple developer tools. Review the installer prompts."
    installer=$(curl -fsSL --proto '=https' https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)
    /bin/bash -c "$installer"
    unset installer
fi
[[ -x $brew ]] || { echo "Homebrew installation incomplete. Retry bash build-macos.sh." >&2; exit 1; }
export PATH="$prefix/bin:$prefix/sbin:$PATH"
if ! xcrun --sdk macosx --show-sdk-path >/dev/null 2>&1 || ! xcrun --find clang++ >/dev/null 2>&1; then
    echo "Complete Apple's Command Line Tools dialog. Waiting up to 30 minutes..."
    xcode-select --install || true
    for ((attempt=0; attempt<360; attempt++)); do
        if xcrun --sdk macosx --show-sdk-path >/dev/null 2>&1 && xcrun --find clang++ >/dev/null 2>&1; then break; fi
        sleep 5
    done
    if (( attempt == 360 )); then
        echo "Apple tools unavailable. Check docs/build.md and rerun bash build-macos.sh." >&2
        exit 1
    fi
fi
formulas=(pkgconf autoconf automake autoconf-archive libtool nasm openssl@3)
if ! python3 -c 'import sys, venv; sys.exit(sys.version_info[:2] != (3, 12))' 2>/dev/null; then
    formulas+=(python@3.12)
    export PATH="$prefix/opt/python@3.12/libexec/bin:$PATH"
fi
missing=()
for formula in "${formulas[@]}"; do
    "$brew" list --versions "$formula" >/dev/null || missing+=("$formula")
done
if (( ${#missing[@]} )); then "$brew" install "${missing[@]}"; fi
export PATH="$prefix/opt/openssl@3/bin:$PATH"
hash -r
for tool in git python3 pkg-config autoconf automake glibtoolize nasm openssl xcrun codesign ditto sips iconutil shasum; do
    command -v "$tool" >/dev/null || { echo "Missing $tool after setup. See docs/build.md." >&2; exit 1; }
done
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
[[ -d $SDKROOT ]] || { echo "Select Xcode with xcode-select first." >&2; exit 1; }
export MACOSX_DEPLOYMENT_TARGET=14.0
# The protocol test compares its temporary path with a canonical output path.
export TMPDIR="$(cd "${TMPDIR:-/tmp}" && pwd -P)/"
mkdir -p "$work"
work=$(cd "$work" && pwd -P)
prepare_desktop_python "$work"

qt="$work/qt/6.10.1/macos"
if [[ ! -x "$qt/bin/qmake" || ! -x "$qt/bin/macdeployqt" || ! -x "$qt/bin/lrelease" ||
      ! -f "$qt/plugins/platforms/libqcocoa.dylib" || ! -f "$qt/plugins/platforms/libqoffscreen.dylib" ||
      ! -f "$qt/qml/QtQuick/Controls/qmldir" ]]; then
    (cd "$work" && python -m aqt install-qt mac desktop 6.10.1 clang_64 -O "$work/qt" \
        --archives qtbase qtdeclarative qtsvg qttools qttranslations)
fi
export PATH="$qt/bin:$PATH"
[[ $("$qt/bin/qmake" -query QT_VERSION) == 6.10.1 ]] || { echo "Incomplete Qt kit." >&2; exit 1; }

export VCPKG_ROOT="$work/vcpkg" VCPKG_DISABLE_METRICS=1 VCPKG_MAX_CONCURRENCY="$jobs"
cmake -DMB2_DEPENDENCIES_DIR="$work" -P cmake/FetchDependencies.cmake
sdk="$work/$(cat "$work/sdk-directory.txt")"
for patch in "$root"/third_party/mega-sdk/{000[2-9],001[0123456]}-*.patch; do
    if ! git -C "$sdk" apply --reverse --check "$patch" 2>/dev/null; then
        git -C "$sdk" apply --check "$patch"
        git -C "$sdk" apply "$patch"
    fi
done
[[ -x "$VCPKG_ROOT/vcpkg" ]] || "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics

build="$work/build"
deps="$build/vcpkg_installed/$triplet"
export PKG_CONFIG_PATH="$deps/lib/pkgconfig:$deps/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake --preset release -B "$build" -DVCPKG_ROOT="$VCPKG_ROOT" -DMB2_SDK_SOURCE="$sdk" \
    -DVCPKG_TARGET_TRIPLET="$triplet" -DCMAKE_OSX_ARCHITECTURES="$arch" -DMB2_BUILD_DESKTOP=ON -DBUILD_TESTING=ON -DMB2_TEST_OPENSSL="$prefix/opt/openssl@3/bin/openssl" \
    -DMB2_EXTERNAL_QT=ON -DCMAKE_PREFIX_PATH="$qt" \
    -DMB2_ENABLE_SDK_ROUTE_PROVIDER=ON -DMB2_TEST_MEGACRYPTER=ON \
    -DMB2_LOGIN_KEYCHAIN="${MB2_LOGIN_KEYCHAIN:-OFF}" -DMB2_TEST_NATIVE_CREDENTIAL_VAULT=OFF -DPython3_EXECUTABLE="$work/venv/bin/python"
cmake --build "$build" --parallel "$jobs"
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QML_IMPORT_PATH="$qt/qml"
echo "Testing $arch (MB2_NO_TEST_TIMEOUTS=${MB2_NO_TEST_TIMEOUTS:-OFF})"
PYTHONUNBUFFERED=1 ctest --test-dir "$build" --output-on-failure --no-tests=error --output-junit "$build/tests.xml"

python -I -B "$root/scripts/verify_desktop_tests.py" "$build/tests.xml" OFF

# Use a fresh staging directory so incremental builds never ship obsolete files.
stage=$(mktemp -d "$work/package.XXXXXXXX")
trap 'rm -rf -- "$stage"' EXIT
cmake --install "$build" --prefix "$stage"
app="$stage/megabasterd2.app"
resources="$app/Contents/Resources"
cp -R "$stage/share/licenses/megabasterd2" "$resources/licenses"
test -f "$app/Contents/PlugIns/platforms/libqcocoa.dylib"
# macdeployqt ships the Cocoa backend only. Include the matching test plugin.
if [[ ! -f "$app/Contents/PlugIns/platforms/libqoffscreen.dylib" ]]; then
    cp "$qt/plugins/platforms/libqoffscreen.dylib" "$app/Contents/PlugIns/platforms/"
fi
test -f "$app/Contents/PlugIns/platforms/libqoffscreen.dylib"
icons="$stage/MegaBasterd2.iconset"
mkdir "$icons"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" src/ui/assets/app-spade.png --out "$icons/icon_${size}x$size.png" >/dev/null
    sips -z "$((2*size))" "$((2*size))" src/ui/assets/app-spade.png --out "$icons/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons" -o "$resources/MegaBasterd2.icns"
plutil -replace CFBundleIconFile -string MegaBasterd2.icns "$app/Contents/Info.plist"
for tool in "$resources"/media/*; do
    codesign --force --sign - --timestamp=none "$tool"
done
codesign --force --deep --sign - --timestamp=none "$app"
version=$(python -c 'import json; print(json.load(open("vcpkg.json"))["version-string"])')
name="MegaBasterd2-$version-macOS-$arch$variant.zip"
mv "$app" "$stage/MegaBasterd2.app"
ditto -c -k --sequesterRsrc --keepParent "$stage/MegaBasterd2.app" "$stage/$name"
ditto -x -k "$stage/$name" "$stage/verify"
bundle="$stage/verify/MegaBasterd2.app/Contents"
codesign --verify --deep --strict "$stage/verify/MegaBasterd2.app"
(
    cd "$stage/verify"
    export PATH=/usr/bin:/bin:/usr/sbin:/sbin
    unset QML_IMPORT_PATH QML2_IMPORT_PATH QT_PLUGIN_PATH QT_QPA_PLATFORM_PLUGIN_PATH DYLD_LIBRARY_PATH DYLD_FRAMEWORK_PATH
    "$bundle/Resources/media/ffmpeg" -version >/dev/null
    "$bundle/Resources/media/ffprobe" -version >/dev/null
    export HOME="$stage/profile"
    mkdir -p "$HOME"
    "$bundle/MacOS/megabasterd2" --check-startup en
    for translation in "$root"/src/ui/i18n/megabasterd2_*.ts; do
        language=${translation##*/megabasterd2_}
        "$bundle/MacOS/megabasterd2" --check-startup "${language%.ts}"
    done
)
(cd "$stage" && shasum -a 256 "$name" > "$name.sha256")
mv -f "$stage/$name" "$stage/$name.sha256" "$work/"
echo "Verified $work/$name"
