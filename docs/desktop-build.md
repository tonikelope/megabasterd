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

[Download the source ZIP](https://github.com/tonikelope/megabasterd/archive/refs/heads/master.zip), extract it and open a terminal in the folder containing `vcpkg.json`. An existing clone works too. To reproduce a release, use its source archive or check out its exact tag. The separate ARM64 Docker build requires a Git clone.

The native scripts install missing host tools on the supported systems, then fetch Qt, the patched MEGA SDK and [FFmpeg and FFprobe](../scripts/prepare_video.py). Stay nearby for package manager, license and administrator prompts on the first run. Installed system packages remain available after the build. Keep the output directory to reuse downloaded dependencies. No Java installation is required.

Before packaging, all three desktop scripts [check the CTest report](../scripts/verify_desktop_tests.py). Failed, skipped or missing required tests stop the build. The local proxy fixtures use OpenSSL from Git for Windows, Ubuntu or Homebrew. The [test requirements and recovery instructions](build.md#native-desktop-builds) cover all three systems. Tests that need a native credential store run on Windows and are optional on Linux. The macOS build leaves those tests disabled. Unset `MB2_TEST_*` environment variables before building, except for the documented Linux keyring option.

## Build on Windows

### 1. Build and test

Use a normal x64 Windows desktop session and a short writable source path. Close any running copy from the tray before replacing the launcher. From PowerShell run

```powershell
.\build-windows.cmd
```

The script uses existing tools when available. It uses [WinGet](https://learn.microsoft.com/windows/package-manager/winget/) to install missing Git, Python 3.12 x64 and Visual Studio Build Tools with the C++ workload, Windows SDK, CMake and Ninja. It can add the workload to an existing Build Tools installation. If WinGet is unavailable, install or update Microsoft App Installer. Approve installer prompts and rerun the same command after any required restart.

CMake downloads the pinned WebView2 SDK from NuGet and verifies its SHA-512 digest. The app can open MEGA pages in the system browser if the WebView2 Runtime is unavailable.

The script sets up the x64 compiler, installs the Python test tools in a private environment, downloads Qt 6.10.1 and the [pinned SDK and vcpkg revisions](../cmake/DependencyRevisions.cmake), applies the desktop patches and builds Release with Ninja. Keep the first build running while vcpkg compiles its dependencies.

### Optional Windows installer

To build the portable files and installer together, run the command below. Only this option installs [Inno Setup 6](https://jrsoftware.org/isdl.php) if needed. If you supply a portable `ISCC.exe` on PATH, use version 6.7 or later.

```powershell
.\build-windows.cmd --installer
if ($LASTEXITCODE -ne 0) { throw "Windows packaging failed" }
```

The additional files are `out\windows\MegaBasterd2-<version>-Windows-x64-Setup.exe` and its `.exe.sha256` checksum. Setup installs the extracted runtime under `%LOCALAPPDATA%\Programs\MegaBasterd2` and registers an uninstaller. Removing the application preserves the user profile. The portable ZIP needs no installer.

### 2. Run the portable Windows app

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

This section builds the native **x86-64 desktop application**. For ARM64, see [the Docker cross-build](docker.md#build-the-arm64-docker-package-from-source). These commands target Ubuntu 24.04 LTS with GCC 13 and Python 3.12. The build was tested from a clean Ubuntu 24.04 container under WSL2. A minimal image needs a regular user with sudo access to APT. Docker is optional for native desktop builds. Graphical startup checks use Qt’s offscreen plugin. A normal desktop session is needed to use the application.

### 1. Build and test

Use a regular user account and a short writable path without spaces on a native Linux filesystem. In WSL, extract the source inside Ubuntu, away from the Windows mount.

```bash
bash build-linux.sh
```

On Ubuntu 24.04 x64 the script checks the [system package list](../build-linux.sh) and uses `sudo apt-get` only when packages are missing. Review the list printed before the password prompt. Compilation and tests run as your regular user. Other distributions need equivalent packages supplied separately.

The [Linux build script](../build-linux.sh) creates an isolated Python environment and installs CMake 3.31.6, Ninja 1.13.2, aqtinstall 3.3.0 and PyCryptodome 3.23.0. It downloads the Qt 6.10.1 GCC kit with ICU, X11 and Wayland plugins, checks out the [pinned SDK and vcpkg](../cmake/DependencyRevisions.cmake), applies SDK patches 0002–0016, builds Release, runs local tests and creates a ZIP. It checks every language and reads video metadata from the extracted package. No MEGA account or transfer quota is required. Allow extra time and disk space on the first run.

### Compare a local Linux build with a release

Use the same application version and architecture. Verify the downloaded ZIP against the SHA-256 digest on GitHub and the local ZIP against its own checksum. A rebuild can have a different hash because archive timestamps, file permissions, build paths and compiled code can vary. The checksums verify each archive independently.

To compare the file lists in Bash, set `release` and `local_zip` to the two ZIP paths. The following commands check both archives before comparing the sorted paths, including duplicate entries.

```bash
unzip -tq "$release" && unzip -tq "$local_zip" &&
  diff -u <(unzip -Z1 "$release" | LC_ALL=C sort) <(unzip -Z1 "$local_zip" | LC_ALL=C sort)
```

A successful diff with no output means the paths match. For changed binaries, extract the archives into separate directories and compare `readelf -dW` for dependencies and runtime paths and `readelf --dyn-syms -W` for imported and exported symbols. Matching lists alone cannot establish identical behavior. Check the build's CTest results and the startup checks on the extracted package too.

### 2. Run the Linux desktop app

For embedded MEGA pages, install the optional WebKitGTK 4.1 runtime (libwebkit2gtk-4.1-0 on Ubuntu). The system browser remains available without it.

For persistent accounts and queued links, use an unlocked Secret Service keyring. On a minimal Ubuntu desktop without a provider, install `gnome-keyring` and sign out and back in. The development libraries alone do not provide a running keyring. Keep your regular desktop login and keyring available when restarting the app.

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

Open **Settings → General → Load translation** and choose a trusted Qt `.qm` file. A preview immediately overrides matching messages for this session. Missing messages use the selected built-in language. An invalid selection leaves the current translation in place.

- Enable **Keep a local copy for future sessions** to save the preview in this application's local data directory. You can move or edit the original without affecting this copy. Load the edited file again and enable the switch to replace the saved copy.
- Previewing another file leaves the previous copy scheduled for the next launch. Check the filename shown below the switch. Turn off the switch on a saved translation to keep using it just until you exit.
- **Reset** or choosing a built-in language ends the preview and removes the saved translation. The original file is untouched. Profile exports do not include the translation or permission to activate it.
- Startup checks the local copy against its saved digest. If it is missing, changed or invalid, the app uses the built-in language and reports the failure in Settings. Load and save a trusted file again to restore it.

Use a standalone QM of at most 16 MiB containing at least one matching application message. These checks cannot guarantee trustworthy wording. Only use files from sources you trust.

For an editable Qt Linguist catalog, compile it with `lrelease megabasterd2_it_IT.ts -qm preview.qm`. To start with a translation from the command line, close MegaBasterd2 completely, including its tray icon. Launch the desktop executable from a terminal with `megabasterd2 --translation "/absolute/path/preview.qm"` (on Windows use `bin\megabasterd2.exe` in the installed folder). Use only trusted QM files. The preview overrides matching strings for this run. Missing messages use the selected language. To keep this preview, enable the same switch in Settings. Invalid files supplied on the command line cause startup to fail.

## Build on macOS

Build on the Mac where you want to run the app. The local script creates a standalone `MegaBasterd2.app` inside a ZIP. You do not need a GitHub Actions runner. This preview still needs validation on Mac hardware.

| Mac running macOS 14 or later | Expected `uname -m` | Default output |
| --- | --- | --- |
| Apple Silicon | `arm64` | `out/macos-arm64/` |
| Intel | `x86_64` | `out/macos-x86_64/` |

### Build locally on your Mac (recommended)

#### 1. Build and test

[Download the source ZIP](https://github.com/tonikelope/megabasterd/archive/refs/heads/master.zip), extract it and open Terminal in the folder containing `build-macos.sh`. If you already have the source, use that folder.

```bash
bash build-macos.sh
```

On the first run, stay near the Mac to review the official [Homebrew installer](https://brew.sh/) and any Apple Command Line Tools prompts. You may need an administrator password. The script installs missing build tools, uses Python 3.12, downloads Qt and the pinned dependencies, compiles, runs CTest and verifies the packaged app. It sets PATH for this build only. Homebrew and its packages remain installed for reuse.

Run Terminal natively, with Rosetta disabled. Keep separate work directories for Intel and Apple Silicon. On a smaller Mac, use `MB2_JOBS=2 bash build-macos.sh`.

The [dependency pins](../cmake/DependencyRevisions.cmake) select the exact MEGA SDK commit. The build downloads it into `sdk-<first 12 commit digits>` under the architecture’s work directory, then applies patches 0002 through 0016. Check `sdk-directory.txt` there to see which checkout is active. You can rerun the same command after an SDK update. It preserves the previous checkout and reuses the Qt and vcpkg caches. Windows and Linux use the same SDK selection process.

If a slow Mac hits a test deadline, use `MB2_NO_TEST_TIMEOUTS=ON bash build-macos.sh` for one run. All tests still run. [Diagnose a stalled build](build.md#test-timeouts-and-local-servers) before leaving it unattended.

Wait for the final `Verified` line. The first run downloads Qt and builds SDK dependencies. The script runs local tests with the native credential tests disabled, packages Qt and the media tools, signs the app locally, extracts the archive and checks the app signature, FFmpeg, FFprobe and offscreen startup in English and every translated language. This does not exercise a visible Mac window or account persistence.

If the build stops, keep the work directory. Check the first error and [Mac troubleshooting](build.md#build-the-desktop-on-your-own-mac), then rerun `bash build-macos.sh` from the same directory.

#### 2. Open the app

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
