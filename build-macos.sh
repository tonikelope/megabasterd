#!/usr/bin/env bash
# Build, test and package a native macOS app with a local ad hoc signature.
set -euo pipefail

[[ $(uname -s) == Darwin ]] || { echo "Run on a Mac with Xcode installed." >&2; exit 1; }
arch=$(uname -m)
case "$arch" in
    arm64) triplet=arm64-osx ;;
    x86_64) triplet=x64-osx ;;
    *) echo "Unsupported Mac architecture: $arch" >&2; exit 1 ;;
esac
root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
cd "$root"
work=${MB2_WORK_DIR:-"$root/out/macos-$arch"}
jobs=${MB2_JOBS:-4}
case "${MB2_LOGIN_KEYCHAIN:-OFF}" in
    ON) variant="-login-keychain" ;;
    OFF) variant="" ;;
    *) echo "MB2_LOGIN_KEYCHAIN must be ON or OFF." >&2; exit 1 ;;
esac
[[ $jobs =~ ^[1-9][0-9]*$ ]] || { echo "Invalid job count." >&2; exit 1; }
for tool in git python3 pkg-config autoconf automake glibtoolize xcrun codesign ditto; do
    command -v "$tool" >/dev/null || { echo "Missing $tool. See README.md." >&2; exit 1; }
done
export SDKROOT=$(xcrun --sdk macosx --show-sdk-path)
[[ -d $SDKROOT ]] || { echo "Select Xcode with xcode-select first." >&2; exit 1; }
export MACOSX_DEPLOYMENT_TARGET=14.0
# The protocol test compares its temporary path with a canonical output path.
export TMPDIR="$(cd "${TMPDIR:-/tmp}" && pwd -P)/"
mkdir -p "$work"
work=$(cd "$work" && pwd -P)
[[ -x "$work/venv/bin/python" ]] || python3 -m venv "$work/venv"
export PATH="$work/venv/bin:$PATH"
export PIP_DISABLE_PIP_VERSION_CHECK=1
python -m pip install --disable-pip-version-check --quiet cmake==3.31.6 ninja==1.13.2 aqtinstall==3.3.0 pycryptodome==3.23.0

qt="$work/qt/6.10.1/macos"
if [[ ! -x "$qt/bin/qmake" || ! -x "$qt/bin/macdeployqt" || ! -x "$qt/bin/lrelease" ||
      ! -f "$qt/plugins/platforms/libqcocoa.dylib" || ! -d "$qt/qml/QtQuick/Controls" ]]; then
    (cd "$work" && python -m aqt install-qt mac desktop 6.10.1 clang_64 -O "$work/qt" \
        --archives qtbase qtdeclarative qtsvg qttools qttranslations)
fi
export PATH="$qt/bin:$PATH"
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
deps="$build/vcpkg_installed/$triplet"
export PKG_CONFIG_PATH="$deps/lib/pkgconfig:$deps/share/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
cmake --preset release -B "$build" -DVCPKG_ROOT="$VCPKG_ROOT" -DMB2_SDK_SOURCE="$work/sdk" \
    -DVCPKG_TARGET_TRIPLET="$triplet" -DCMAKE_OSX_ARCHITECTURES="$arch" -DMB2_BUILD_DESKTOP=ON \
    -DMB2_EXTERNAL_QT=ON -DCMAKE_PREFIX_PATH="$qt" \
    -DMB2_ENABLE_SDK_ROUTE_PROVIDER=ON -DMB2_TEST_MEGACRYPTER=ON \
    -DMB2_LOGIN_KEYCHAIN="${MB2_LOGIN_KEYCHAIN:-OFF}" -DMB2_TEST_NATIVE_CREDENTIAL_VAULT=OFF -DPython3_EXECUTABLE="$work/venv/bin/python"
cmake --build "$build" --parallel "$jobs"
export QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software QML_IMPORT_PATH="$qt/qml"
echo "Testing $arch (MB2_NO_TEST_TIMEOUTS=${MB2_NO_TEST_TIMEOUTS:-OFF})"
PYTHONUNBUFFERED=1 ctest --test-dir "$build" --output-on-failure --no-tests=error --output-junit "$build/tests.xml"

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
    "$bundle/MacOS/megabasterd2" --check-startup en
    "$bundle/MacOS/megabasterd2" --check-startup es
)
(cd "$stage" && shasum -a 256 "$name" > "$name.sha256")
mv -f "$stage/$name" "$stage/$name.sha256" "$work/"
echo "Verified $work/$name"
