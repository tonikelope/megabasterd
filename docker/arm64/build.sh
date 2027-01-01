#!/usr/bin/env bash
# Called inside a disposable Ubuntu amd64 container. No host paths except the inputs and output.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
mkdir /arm
cd /arm
tar xf /input/source.tar
[[ ${JOBS:-6} =~ ^[1-9][0-9]*$ ]] || exit 2
ln -s /input/x.zip x.zip
apt-get update
apt-get install -y --no-install-recommends g++-aarch64-linux-gnu git pkg-config curl ca-certificates python3-venv ninja-build cmake unzip patchelf libgl1 libglib2.0-0t64 libfontconfig1 libxkbcommon0 libegl1 libdbus-1-3
python3 -m venv venv
export PATH="/arm/venv/bin:$PATH"
pip install aqtinstall==3.3.0
aqt install-qt linux desktop 6.10.1 linux_gcc_64 -O host --archives icu qtbase qtdeclarative qtsvg qttranslations qttools qtwayland
ln -s host/6.10.1/gcc_64 hostqt
aqt install-qt linux_arm64 desktop 6.10.1 linux_gcc_arm64 -O qt --archives icu qtbase qtdeclarative qtsvg qttranslations qttools
cmake -DMB2_DEPENDENCIES_DIR=/arm -P src/cmake/FetchDependencies.cmake
sdk="/arm/$(cat /arm/sdk-directory.txt)"
for patch in /arm/src/third_party/mega-sdk/{000[2-9],001[0123456]}-*.patch; do
    git -C "$sdk" apply --reverse --check "$patch" 2>/dev/null || git -C "$sdk" apply "$patch"
done
cp src/docker/arm64/toolchain.cmake tool.cmake
curl -fsSL --retry 3 https://codeload.github.com/curl/curl/tar.gz/curl-8_21_0 -o curl.tar.gz
echo 'ec753aa6f408a3ca9f0d6d5f7a77417aecd1544db13c03ae5d443612bf367364  curl.tar.gz' | sha256sum -c -
mkdir curl
tar xf curl.tar.gz -C curl --strip-components=1
dpkg --add-architecture arm64
sed -i '/^Types:/a Architectures: amd64' /etc/apt/sources.list.d/ubuntu.sources
echo 'deb [arch=arm64] http://ports.ubuntu.com/ubuntu-ports noble main universe' >/etc/apt/sources.list.d/arm.list
apt-get update
mkdir -p sys
(cd sys
apt-get download libsepol-dev:arm64 libgcrypt20-dev:arm64 libgpg-error-dev:arm64 libcrypto++-dev:arm64 libcrypto++8t64:arm64 libsodium-dev:arm64 libsodium23:arm64 libuv1-dev:arm64 libuv1t64:arm64 libsqlite3-dev:arm64 libsqlite3-0:arm64 libssl-dev:arm64 libssl3t64:arm64 libicu-dev:arm64 libicu74:arm64 libsecret-1-dev:arm64 libsecret-1-0:arm64 libglib2.0-dev:arm64 libglib2.0-0t64:arm64 zlib1g-dev:arm64 zlib1g:arm64 libgl-dev:arm64 libglx-dev:arm64 libopengl-dev:arm64 libgl1:arm64 libglx0:arm64 libopengl0:arm64 libzstd-dev:arm64 libzstd1:arm64 libpcre2-dev:arm64 libffi-dev:arm64 libmount-dev:arm64 libblkid-dev:arm64 libselinux1-dev:arm64 libegl-dev:arm64 libegl1:arm64
# Include the runtime SONAMEs referenced by Qt, GLib and libsecret during cross-linking.
apt-get download libgcrypt20:arm64 libgpg-error0:arm64 libmount1:arm64 libblkid1:arm64 libselinux1:arm64 libffi8:arm64 libpcre2-8-0:arm64 libbz2-1.0:arm64     libfontconfig1:arm64 libfreetype6:arm64 libpng16-16t64:arm64 libbrotli1:arm64 libexpat1:arm64 libxkbcommon0:arm64 libdbus-1-3:arm64 libglvnd0:arm64     libx11-6:arm64 libxcb1:arm64 libxau6:arm64 libxdmcp6:arm64 libsystemd0:arm64 liblzma5:arm64 liblz4-1:arm64 libcap2:arm64 libbsd0:arm64 libmd0:arm64
for p in *.deb;do dpkg-deb -x "$p" .;done)
export PKG_CONFIG_LIBDIR=/arm/sys/usr/lib/aarch64-linux-gnu/pkgconfig:/arm/sys/usr/share/pkgconfig PKG_CONFIG_SYSROOT_DIR=/arm/sys
cmake -S curl -B cb -DCMAKE_TOOLCHAIN_FILE=/arm/tool.cmake -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBDIR=lib/aarch64-linux-gnu -DCMAKE_BUILD_TYPE=Release -DBUILD_CURL_EXE=OFF -DBUILD_TESTING=OFF -DBUILD_EXAMPLES=OFF -DBUILD_SHARED_LIBS=ON -DBUILD_STATIC_LIBS=OFF -DCURL_USE_OPENSSL=ON -DCURL_ZSTD=ON -DCURL_USE_LIBPSL=OFF -DUSE_NGHTTP2=OFF -DCURL_BROTLI=OFF -DCURL_USE_LIBSSH2=OFF -DCURL_DISABLE_WEBSOCKETS=OFF -G Ninja
cmake --build cb -j"${JOBS:-6}"
DESTDIR=/arm/sys cmake --install cb
for spec in 'unofficial-sqlite3 sqlite3 unofficial::sqlite3::sqlite3' 'unofficial-sodium libsodium unofficial-sodium::sodium' 'cryptopp libcrypto++ cryptopp::cryptopp' 'libuv libuv libuv::uv';do
 set -- $spec
 d=sys/usr/lib/aarch64-linux-gnu/cmake/$1
 mkdir -p "$d"
 printf 'if(NOT TARGET %s)\nfind_package(PkgConfig REQUIRED)\npkg_check_modules(%s REQUIRED IMPORTED_TARGET GLOBAL %s)\nadd_library(%s ALIAS PkgConfig::%s)\nendif()\n' "$3" "$1" "$2" "$3" "$1" >"$d/${1}Config.cmake"
done
cmake -S src -B build -G Ninja -DCMAKE_TOOLCHAIN_FILE=/arm/tool.cmake -DCMAKE_PREFIX_PATH=/arm/qt/6.10.1/gcc_arm64 -DQT_HOST_PATH=/arm/hostqt -DMB2_EXTERNAL_QT=ON -DMB2_ENABLE_SDK_ROUTE_PROVIDER=ON -DMB2_BUILD_DESKTOP=ON -DVCPKG_ROOT=/arm/vcpkg -DMB2_SDK_SOURCE="$sdk" -DBUILD_TESTING=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS_RELEASE="-O2 -DNDEBUG"
ninja -C build -j"${JOBS:-6}" megabasterd2
python3 src/docker/arm64/package.py
