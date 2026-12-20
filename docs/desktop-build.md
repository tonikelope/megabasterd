# Build the desktop app from source

<div align="justify">

[Back to the README](../README.md)

- [Windows](#build-on-windows)
- [Linux](#build-on-linux)
- [macOS](#build-on-macos) or [a hosted Mac in your fork](#build-macos-in-a-fork-with-github-actions)
- [Troubleshooting and development builds](build.md)

**Build locally on your own computer.** No fork or GitHub Actions setup is required. Choose your host below for prerequisites, build steps and package verification. Run the command from the repository root. The native scripts build Release, run local tests with synthetic data and package the app with its runtime dependencies. The ARM64 cross-build produces a Docker package. See the [Docker build and startup check](docker.md#build-the-arm64-docker-package-from-source). The first run needs internet access. You do not need a MEGA account to build.

| Build host | Command | Output directory |
| :--- | :--- | :--- |
| [Windows x64](#build-on-windows) | `.\build-windows.cmd` | `out\windows\` |
| [Ubuntu 24.04 x64](#build-on-linux) | `bash build-linux.sh` | `out/linux/` |
| [ARM64 Docker package on Linux x64](docker.md#build-the-arm64-docker-package-from-source) | `bash docker/build-arm64.sh /absolute/path/to/Linux-x64.zip` | `docker/dist/` |
| [macOS on Apple Silicon or Intel](#build-on-macos) | `bash build-macos.sh` | `out/macos-arm64/` or `out/macos-x86_64/` |

The examples build the default branch. To reproduce a release, add `--branch <tag>` after `git clone`, replacing `<tag>` with the exact release tag. In an existing clone, check `git status` and `git rev-parse HEAD` before building. For a desktop source ZIP, extract it and start in the directory containing `vcpkg.json`. Skip the clone and directory change. The ARM64 Docker build requires a Git clone.

The scripts fetch Qt, the patched MEGA SDK and [FFmpeg and FFprobe](../scripts/prepare_video.py). Git is required even with a source ZIP. Keep the build directory to reuse dependencies. No Java installation is required.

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
git clone https://github.com/tonikelope/megabasterd.git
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

### 3. Run the portable Windows app

Open **`out\windows`**. The default portable build writes three files.

| File | Purpose |
| :--- | :--- |
| `MegaBasterd2.exe` | Portable launcher with the app, Qt, plugins, translations and runtime libraries embedded. |
| `MegaBasterd2-<version>-Windows-x64.zip` | The **same EXE**, the project LICENSE and third-party notices in `licenses/`. |
| `MegaBasterd2-<version>-Windows-x64.zip.sha256` | SHA-256 checksum of the ZIP. |

To start the app, close any running instance from the tray and double-click `out\windows\MegaBasterd2.exe`. No extraction is needed for this file.

**Optional integrity check.** In PowerShell, compare the computed hash with the one in the checksum file before sharing the ZIP.

```powershell
$version = (Get-Content -LiteralPath .\vcpkg.json -Raw | ConvertFrom-Json).'version-string'
$zip = Get-Item -LiteralPath ".\out\windows\MegaBasterd2-$version-Windows-x64.zip" -ErrorAction Stop
$expected = (Get-Content -LiteralPath "$($zip.FullName).sha256" -Raw -ErrorAction Stop).Trim().Split(" ")[0]
if ((Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256 -ErrorAction Stop).Hash -ne $expected) { throw "ZIP checksum mismatch" }
"Verified $($zip.Name)"
```

The unsigned launcher extracts its runtime to a unique temporary directory and cleans it up on normal exit. If the configured temporary path is too long to load the Qt plugins, the launcher uses a short directory under the current user’s local application data for that run. Settings and queues stay in your Windows profile.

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
git clone https://github.com/tonikelope/megabasterd.git &&
cd megabasterd &&
bash build-linux.sh
```

If you already have the source, run **`bash build-linux.sh`** at its root. The [Linux build script](../build-linux.sh) creates an isolated Python environment and installs CMake 3.31.6, Ninja 1.13.2, aqtinstall 3.3.0 and PyCryptodome 3.23.0. It downloads the Qt 6.10.1 GCC kit with ICU, X11 and Wayland plugins, checks out the [pinned SDK and vcpkg](../cmake/DependencyRevisions.cmake), applies SDK patches 0002–0013, builds Release, runs local tests and creates a ZIP. It checks every language and reads video metadata from the extracted package. No MEGA account or transfer quota is required. Allow extra time and disk space on the first run.

### 3. Run the Linux desktop app

On a graphical desktop, extract the ZIP into a new folder and run `bin/megabasterd2` inside the extracted application folder. Keep the directory structure intact.

**Terminal alternative with an integrity check.** The build places the ZIP and its checksum in `out/linux`. Extract to a fresh directory on a Linux filesystem with execution permissions. Run these commands from the checkout after the build.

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
| Use a separate directory for the build and verification | `export MB2_WORK_DIR="$PWD/out/linux-dev" && bash build-linux.sh` |
| Also test the native keyring, queue and extended UI with synthetic data | `MB2_TEST_NATIVE_CREDENTIAL_VAULT=ON bash build-linux.sh` |
| Inspect test results | `out/linux/build/tests.xml` and `out/linux/build/Testing/Temporary/LastTest.log` |

For keyring, display and dependency problems, see [Linux build and troubleshooting](build.md#linux-x64-desktop).

## Preview a translation

Open **Settings → General → Load translation** and choose a trusted Qt `.qm` file. The interface updates immediately. **Reset** restores the selected language and leaves the file untouched. An invalid file leaves the current translation in place. The preview lasts for this session only and never changes the saved language.

For an editable Qt Linguist catalog, compile it with `lrelease megabasterd2_it_IT.ts -qm preview.qm`. To start with a translation from the command line, close MegaBasterd2 completely, including its tray icon. Launch the desktop executable from a terminal with `megabasterd2 --translation "/absolute/path/preview.qm"` (on Windows use `bin\megabasterd2.exe` in the installed folder). Use only trusted QM files. The preview overrides matching strings for this run. Missing messages use the selected language. Changing language or restarting normally ends the preview. Invalid files supplied on the command line cause startup to fail.

## Build on macOS

Build on the Mac where you want to run the app. The local script creates a standalone `MegaBasterd2.app` inside a ZIP. You do not need a GitHub Actions runner. This preview still needs validation on Mac hardware.

| Mac running macOS 14 or later | Expected `uname -m` | Default output |
| --- | --- | --- |
| Apple Silicon | `arm64` | `out/macos-arm64/` |
| Intel | `x86_64` | `out/macos-x86_64/` |

### Build locally on your Mac (recommended)

#### 1. Prepare the Mac

Install [Xcode](https://developer.apple.com/xcode/), open it once to finish setup, then install [Homebrew](https://brew.sh/) and follow its shell setup instructions. In a new Terminal, check the selected tools and install the remaining prerequisites.

```bash
sw_vers -productVersion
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

Check that Xcode reports a version, the SDK path exists and Python reports 3.12. If Apple Silicon reports `x86_64`, reopen Terminal without Rosetta and repeat the checks. If the SDK is missing, select Xcode in **Xcode → Settings → Locations → Command Line Tools**. Resolve any missing tools first. Use the same Terminal session for the build. If you open a new one, repeat the `export PATH` command above.

#### 2. Compile and run the local tests

```bash
git clone https://github.com/tonikelope/megabasterd.git &&
cd megabasterd &&
bash build-macos.sh
```

Already have the source? Run `bash build-macos.sh` in the folder containing `vcpkg.json`. On a smaller Mac, use `MB2_JOBS=2 bash build-macos.sh`.

If a slow Mac hits a test deadline, use `MB2_NO_TEST_TIMEOUTS=ON bash build-macos.sh` for one run. All tests still run. [Diagnose a stalled build](build.md#test-timeouts-and-local-servers) before leaving it unattended.

Wait for the final `Verified` line. The first run downloads Qt and builds SDK dependencies. The script runs local tests with the native credential tests disabled, packages Qt and the media tools, signs the app locally, extracts the archive and checks the app signature, FFmpeg, FFprobe and offscreen startup in English and Spanish. This does not exercise a visible Mac window or account persistence.

If the build stops, keep the work directory. Check the first error and [Mac troubleshooting](build.md#build-the-desktop-on-your-own-mac), then rerun `bash build-macos.sh` from the same directory.

#### 3. Open the app

Open the output folder from the repository root in the same Terminal session.

```bash
open "${MB2_WORK_DIR:-out/macos-$(uname -m)}"
```

In Finder, double-click the ZIP you just built (with `arm64` or `x86_64` in the filename), then open the extracted **MegaBasterd2.app**. Keep the app bundle intact. You can move it to your Applications folder. The adjacent `.sha256` file is a text checksum.

### Keychain for local builds

The default uses the Data Protection Keychain. An ad hoc signature may lack the access group needed to save credentials. For a local build using the traditional login Keychain, run `MB2_LOGIN_KEYCHAIN=ON bash build-macos.sh`. This uses different access controls and omits the Data Protection device-only accessibility attribute. Each build reads and resets only its selected store. Switching does not migrate or erase existing credentials. Run the normal command again to return to the default.

The manual **Build macOS** workflow offers the same option, off by default. The alternative ZIP and its checksum include `-login-keychain` so both variants can coexist. The workflow uploads build artifacts only. It does not publish releases.

The app has an ad hoc signature and no Apple notarization. Build locally on each target Mac. If macOS refuses to open the app, check the exact warning and [Apple’s distribution guide](https://developer.apple.com/macos/distribution/). Keep system security protections enabled.

<details>
<summary>Optional check after copying or storing the ZIP</summary>

Place the ZIP and its original checksum together in a new folder. From that folder, run the following command.

```bash
shasum -a 256 -c MegaBasterd2-*-macOS-*.zip.sha256
```

Expect `OK`. On failure, check the version and architecture, then copy both files again from the build machine. The checksum detects changes to the archive. It cannot identify the publisher.

</details>

### Build macOS in a fork with GitHub Actions

This optional build runs on a [GitHub-hosted Mac](https://docs.github.com/en/actions/reference/runners/github-hosted-runners). You can start it from any computer. It uses the fork’s Actions allowance and requires no MEGA account, Apple signing certificate or repository secrets. Check your [Actions billing settings](https://docs.github.com/en/billing/concepts/product-billing/github-actions) before starting a hosted job.

1. Sign in to GitHub. Open [tonikelope/megabasterd](https://github.com/tonikelope/megabasterd) and choose **Fork → Create fork**. If you already have a fork, use **Sync fork → Update branch** and review any conflicts before continuing. Maintainers can also run the workflow in the original repository.
2. Open **your fork** and check its default branch contains [the workflow](../.github/workflows/macos.yml). In **Actions**, enable workflows if asked. Select **Build macOS → Run workflow**. Choose the branch to build, normally `master`. Make sure the branch has the version of the script you want.
3. Choose `arm64` for Apple Silicon or `x86_64` for Intel. Check **Apple menu → About This Mac** on the target Mac if unsure. Leave **Use the login Keychain** unchecked for the default Data Protection Keychain. For the ad hoc alternative, see [Keychain for local builds](#keychain-for-local-builds).
4. Optionally select **Disable test process timeouts** for diagnosis. The 150-minute job limit still applies. Choose **Run workflow**. Open the new run and check its repository, commit, architecture and Keychain variant. Only a manual run starts a build. Nothing is published to GitHub Releases.
5. On the successful run’s **Summary** page, download the **Artifacts** entry ending in `-bundle` within seven days. Extract this outer archive once. Keep the inner app ZIP beside its `.zip.sha256` file. In Terminal, change to that folder and run the following command.

```bash
shasum -a 256 -c MegaBasterd2-*-macOS-*.zip.sha256
```

Check for `OK` and compare the checksum with the one in the run summary. Extract the inner ZIP on the Mac and move **MegaBasterd2.app** to Applications. This is a self-built, ad hoc signed preview without notarization. Keep macOS security protections enabled.

**Missing Run workflow button?** Check that you are in your fork, have write access and have enabled Actions. GitHub requires [the manual workflow on the default branch](https://docs.github.com/en/actions/how-tos/manage-workflow-runs/manually-run-a-workflow), even if you select another branch for the run. If a runner is unavailable or the build fails, check [macOS troubleshooting](build.md#build-the-desktop-on-your-own-mac).

</div>
