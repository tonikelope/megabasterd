# Build the desktop app from source

<div align="justify">

[Back to the README](../README.md)

- [Windows](#build-on-windows)
- [Linux](#build-on-linux)
- [macOS](#build-on-macos)
- [Troubleshooting and development builds](build.md)

**Build locally on your own computer.** No fork or GitHub Actions setup is required. Choose your host below for prerequisites, build steps and package verification. Run the command from the repository root. The native scripts build Release, run local tests with synthetic data and package the app with its runtime dependencies. The ARM64 cross-build produces a Docker package. See the [Docker build and startup check](docker.md#build-the-arm64-docker-package-from-source). The first run needs internet access. You do not need a MEGA account to build.

| Build host | Command | ZIP and SHA-256 |
| :--- | :--- | :--- |
| [Windows x64](#build-on-windows) | `.\build-windows.cmd` | `out\windows\` |
| [Ubuntu 24.04 x64](#build-on-linux) | `bash build-linux.sh` | `out/linux/` |
| [ARM64 Docker package on Linux x64](docker.md#build-the-arm64-docker-package-from-source) | `bash docker/build-arm64.sh /absolute/path/to/Linux-x64.zip` | `docker/dist/` |
| [macOS on Apple Silicon or Intel](#build-on-macos) | `bash build-macos.sh` | `out/macos-arm64/` or `out/macos-x86_64/` |

The commands below check out `master`, which contains MegaBasterd2. To build a specific release, check out its tag before running the build script. For an existing checkout, check `git status` and `git rev-parse HEAD` before building. For a source ZIP, extract it first and run the build from the directory containing `vcpkg.json`. Git is still required to fetch dependencies. The scripts provide Qt, the patched MEGA SDK and [verified native FFmpeg and FFprobe builds](../scripts/prepare_video.py). No Java installation is required.

## Build on Windows

The same local command builds the desktop app, runs the test suite, checks the portable executable in each language and produces the ZIP. Use a regular Windows x64 desktop session with internet access for the first build. The tests use local fixtures and temporary profiles. They require no MEGA account or transfer quota.

### 1. Install the tools once

| Install | Choose in the installer |
| :--- | :--- |
| [Git for Windows](https://gitforwindows.org/) | Install the x64 edition. Allow Git from the command line. Sign in with an account that can clone this repository when prompted. |
| [Python for Windows](https://www.python.org/downloads/windows/) | Use **Python 3.12 x64** with **pip**, **venv** and the **Python launcher**. Enable **Add python.exe to PATH**. |
| [Visual Studio 2026 or Build Tools](https://visualstudio.microsoft.com/downloads/) | Select **Desktop development with C++**. Include **MSVC x64/x86 build tools**, **Windows 11 SDK** and **C++ CMake tools for Windows**. The CMake component includes Ninja. |

CMake downloads the pinned WebView2 SDK from NuGet and verifies its SHA-512 digest. The EXE uses the installed WebView2 Runtime for MEGA’s web pages. If the runtime is unavailable, you can open the same page in the system browser.

Open a **new PowerShell window** after installation. No separate Qt, MEGA SDK, MEGAcmd or vcpkg setup is needed.

### 2. Clone and build

Start in a short, writable local path. Use a new directory for the clone and close any running copy from the tray before replacing the launcher. The script requires CMake 3.25 or newer and the MSVC x64 redistributable files supplied by the C++ workload.

```powershell
git clone --branch master https://github.com/tonikelope/megabasterd.git
if ($LASTEXITCODE -ne 0) { throw "Clone failed" }
Set-Location -LiteralPath .\megabasterd -ErrorAction Stop
.\build-windows.cmd
if ($LASTEXITCODE -ne 0) { throw "Build failed. Check the first error above." }
```

Already cloned? Run **`.\build-windows.cmd`** from the repository root. The script sets up the x64 compiler, installs the Python test tools in a private environment, downloads Qt 6.10.1 and the [pinned SDK and vcpkg revisions](../cmake/DependencyRevisions.cmake), applies the desktop patches and builds Release with Ninja. Keep the first build running while vcpkg compiles its dependencies.

### Optional Windows installer

To build the portable files and installer together, install [Inno Setup 6.7.3](https://jrsoftware.org/isdl.php) and run the following from the repository root. The build looks for `ISCC.exe` on PATH and in the default per-user and machine-wide Inno Setup 6 directories.

```powershell
.\build-windows.cmd --installer
if ($LASTEXITCODE -ne 0) { throw "Windows packaging failed" }
```

The additional files are `out\windows\MegaBasterd2-<version>-Windows-x64-Setup.exe` and its `.exe.sha256` checksum. Setup installs the extracted runtime under `%LOCALAPPDATA%\Programs\MegaBasterd2` and registers an uninstaller. Removing the application preserves the user profile. The portable ZIP needs no installer.

### 3. Verify and run the Windows ZIP

Open **`out\windows`**. The default portable build writes three files.

| File | Purpose |
| :--- | :--- |
| `MegaBasterd2.exe` | Portable launcher with the app, Qt, plugins, translations and runtime libraries embedded. |
| `MegaBasterd2-<version>-Windows-x64.zip` | The **same EXE**, the project LICENSE and third-party notices in `licenses/`. |
| `MegaBasterd2-<version>-Windows-x64.zip.sha256` | SHA-256 checksum of the ZIP. |

In PowerShell, compare the computed hash with the one in the checksum file before sharing the ZIP.

```powershell
$version = (Get-Content -LiteralPath .\vcpkg.json -Raw | ConvertFrom-Json).'version-string'
$zip = Get-Item -LiteralPath ".\out\windows\MegaBasterd2-$version-Windows-x64.zip" -ErrorAction Stop
$expected = (Get-Content -LiteralPath "$($zip.FullName).sha256" -Raw -ErrorAction Stop).Trim().Split(" ")[0]
if ((Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256 -ErrorAction Stop).Hash -ne $expected) { throw "ZIP checksum mismatch" }
"Verified $($zip.Name)"
```

Exit any running copy from the tray first. Launch `.\out\windows\MegaBasterd2.exe`. The unsigned launcher extracts its runtime to a unique temporary directory and cleans it up on normal exit. If the configured temporary path is too long to load the Qt plugins, the launcher uses a short directory under the current user’s local application data for that run. Settings and queues stay in your Windows profile.

The [build script](../scripts/windows/build.py) verifies the files inside the ZIP against the originals. Building the same commit reproduces the packaging process. Timestamps, compiler versions and local paths can change the hashes between builds.

<details>
<summary><strong>Build again, limit memory use or reuse a Qt kit</strong></summary>

Run the same command after updating the source. It reuses tools and incremental compiler output. To limit parallel compilation on smaller machines, run `.\build-windows.cmd -j 2`.

For an existing Qt kit or a dedicated short build path, use the following options independently or together.

```powershell
.\build-windows.cmd --qt C:\Qt\6.10.1\msvc2022_64 --work-dir C:\mb2-build
```

The work directory must be writable and dedicated to this checkout. Only use the Qt option with a complete matching MSVC x64 kit. See [build details and troubleshooting](build.md) for caches, test logs and recovery after a failed build.

</details>

## Build on Linux

This section builds the native **x86-64 desktop application**. For ARM64, see [the Docker cross-build](docker.md#build-the-arm64-docker-package-from-source). These commands target Ubuntu 24.04 LTS with GCC 13 and Python 3.12. The build was exercised on Ubuntu under WSL2. Graphical startup checks use Qt’s offscreen plugin. A normal desktop session is needed to use the application.

### 1. Install the system packages once

Install these packages in an Ubuntu terminal. Run the build itself as your regular user.

```bash
sudo apt update &&
sudo apt install -y \
  build-essential git curl ca-certificates zip unzip tar xz-utils python3 \
  python3-venv pkg-config autoconf automake autoconf-archive libtool \
  libtool-bin autopoint gettext bison flex gperf libsecret-1-dev libgl-dev \
  libopengl-dev libegl-dev libglu1-mesa-dev libfontconfig1-dev \
  libxkbcommon-dev libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4 \
  libxcb-keysyms1 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 libxcb-image0 \
  libxcb-render-util0 libxi-dev libxrender-dev libxext-dev libx11-dev \
  libwayland-client0 libwayland-cursor0 libwayland-egl1 libdbus-1-3 \
  libssl-dev libgl1 libglx0 libgtk-3-0t64 libgssapi-krb5-2 libx11-xcb1 libxcb-randr0 libxcb-shm0 libxcb-sync1 \
  libxcb-xfixes0 libxcb-render0 fonts-dejavu-core libasound2t64 libpulse0 libva-drm2
```

For embedded MEGA pages, install the optional WebKitGTK 4.1 runtime (libwebkit2gtk-4.1-0 on Ubuntu). The system browser remains available without it.

For persistent accounts and queued links, use an unlocked Secret Service keyring. On a minimal Ubuntu desktop without a provider, install `gnome-keyring` and sign out and back in. The development libraries alone do not provide a running keyring. Keep your regular desktop login and keyring available when restarting the app.

### 2. Clone and build

Start in a new, writable directory on a native Linux filesystem. Use a short path without spaces for the build tools. In WSL, choose a directory inside the distribution to keep the compiler and dependencies off the Windows mount.

```bash
git clone --branch master https://github.com/tonikelope/megabasterd.git &&
cd megabasterd &&
bash build-linux.sh
```

If you already have the source, run **`bash build-linux.sh`** at its root. The [Linux build script](../build-linux.sh) creates an isolated Python environment and installs CMake 3.31.6, Ninja 1.13.2, aqtinstall 3.3.0 and PyCryptodome 3.23.0. It downloads the Qt 6.10.1 GCC kit with ICU, X11 and Wayland plugins, checks out the [pinned SDK and vcpkg](../cmake/DependencyRevisions.cmake), applies SDK patches 0002–0011, builds Release, runs local tests and creates a ZIP. It checks every language and reads video metadata from the extracted package. No MEGA account or transfer quota is required. Allow extra time and disk space on the first run.

### 3. Verify and run the Linux ZIP

The build places the ZIP and its checksum in `out/linux`. Extract to a fresh directory on a Linux filesystem with execution permissions. Run these commands from the checkout after the build.

```bash
version=$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["version-string"])') &&
name="MegaBasterd2-$version-Linux-x64" &&
(
  cd "${MB2_WORK_DIR:-out/linux}" &&
  sha256sum -c "$name.zip.sha256" &&
  preview=$(mktemp -d "$PWD/preview.XXXXXXXX") &&
  echo "Extracting to $preview" &&
  unzip -q "$name.zip" -d "$preview" &&
  "$preview/$name/bin/megabasterd2"
)
```

The command prints the new preview directory. Move the entire extracted application folder to keep it, or remove the preview directory after closing the app. Keep `bin`, `lib`, `plugins`, `qml` and `share` together. The ZIP includes Qt, the SDK dependencies, FFmpeg and FFprobe. The host supplies the graphics stack, desktop services, fonts and certificate store. For Ubuntu machines without development tools, see the [runtime prerequisites](build.md#running-the-linux-zip).

| Task | Command or location |
| :--- | :--- |
| Rebuild after a source update | `bash build-linux.sh` |
| Lower memory use on smaller machines | `MB2_JOBS=2 bash build-linux.sh` (default 4 jobs) |
| Use a separate build directory | `MB2_WORK_DIR="$PWD/out/linux-dev" bash build-linux.sh` |
| Also test the native keyring, queue and extended UI with synthetic data | `MB2_TEST_NATIVE_CREDENTIAL_VAULT=ON bash build-linux.sh` |
| Inspect test results | `out/linux/build/tests.xml` and `out/linux/build/Testing/Temporary/LastTest.log` |

For keyring, display and dependency problems, see [Linux build and troubleshooting](build.md#linux-x64-desktop).

## Build on macOS

The **macOS preview** targets macOS 14 or later and still needs verification on a Mac. Use a Mac with a recent Xcode and the macOS SDK. Start in a native Terminal session. Apple Silicon produces an arm64 app and Intel produces an x86_64 app. Use a separate work directory for each architecture.

### Option 1 — Build locally on your Mac (recommended)

Use the original repository or an extracted source ZIP. This option runs entirely on your Mac, including tests, signing and packaging.

#### 1. Prepare the Mac

Install [Xcode](https://developer.apple.com/xcode/), open it once to finish setup, then install [Homebrew](https://brew.sh/) and follow its shell setup instructions. In a new Terminal, check the selected tools and install the remaining prerequisites.

```bash
xcodebuild -version
xcrun --sdk macosx --show-sdk-path
uname -m
brew install python@3.12 pkgconf autoconf automake autoconf-archive libtool nasm
export PATH="$(brew --prefix python@3.12)/libexec/bin:$PATH"
python3 --version
for tool in git python3 pkg-config autoconf automake glibtoolize nasm xcrun codesign ditto; do
  command -v "$tool" || echo "Missing $tool"
done
```

Resolve any missing tools first. Use the same Terminal session for the build. If you open a new one, repeat the `export PATH` command above.

#### 2. Compile and run the local tests

```bash
git clone --branch master https://github.com/tonikelope/megabasterd.git &&
cd megabasterd &&
bash build-macos.sh
```

Already have the source? Run `bash build-macos.sh` in the folder containing `vcpkg.json`. On a smaller Mac, use `MB2_JOBS=2 bash build-macos.sh`.

The script sets up Qt 6.10.1 and the pinned MEGA SDK, runs CTest, deploys the Qt frameworks and plugins and adds an ad hoc signature. It extracts the ZIP and checks its signature, FFmpeg, FFprobe and startup in English and Spanish. The default tests leave the personal Keychain alone. Check account persistence separately on a test profile before distributing builds.

#### 3. Verify and run the macOS ZIP

Find the ZIP and its checksum in `out/macos-arm64/` on Apple Silicon or `out/macos-x86_64/` on Intel. To verify the checksum and open the extracted app, run this from the repository root.

```bash
version=$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["version-string"])') &&
arch=$(uname -m) &&
name="MegaBasterd2-$version-macOS-$arch.zip" &&
(
  cd "${MB2_WORK_DIR:-out/macos-$arch}" &&
  shasum -a 256 -c "$name.sha256" &&
  preview=$(mktemp -d "$PWD/preview.XXXXXXXX") &&
  echo "Extracting to $preview" &&
  ditto -x -k "$name" "$preview" &&
  codesign --verify --deep --strict "$preview/MegaBasterd2.app" &&
  open "$preview/MegaBasterd2.app"
)
```

You can remove the printed preview directory after closing the app. A local ad hoc signature provides no Developer ID or notarization. For testing on a different Mac, build from the same commit on that machine. See [Apple’s distribution guide](https://developer.apple.com/macos/distribution/).

### Option 2 — Use GitHub Actions (optional)

<details>
<summary>Build on a hosted Mac from the original repository or a fork</summary>

A maintainer can run the workflow in the original repository. You can also run it from your own fork.


1. Open the repository that should run the build. If you use a fork, sync its `master` branch first and open **Actions** in the fork. Enable Actions there if necessary.
2. Select [Build macOS](../.github/workflows/macos.yml) in the Actions sidebar. Choose **Run workflow**, select `master` and start the job. You need write access to that repository.
3. Check that the run points to the intended commit. The job uses a hosted Apple Silicon Mac and consumes [Actions minutes](https://docs.github.com/en/billing/concepts/product-billing/github-actions) for the repository running it. Only manual runs are enabled.

Download the artifact from the successful run within seven days. Extract the outer artifact to find the app ZIP and its checksum. No GitHub Release is published. If GitHub declines to start a runner, use the local Mac instructions above. For failure logs and rebuilds, see [macOS troubleshooting](build.md#build-the-desktop-on-your-own-mac).

</details>

</div>
