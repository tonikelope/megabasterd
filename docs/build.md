# Build and verify

<div align="justify">

## Native desktop builds

Start with the [one-command guide](desktop-build.md). Use a regular terminal in the extracted source tree or clone. Allow network access for the host package manager, GitHub, PyPI, Qt mirrors, Maven Central, NuGet on Windows and dependency downloads by vcpkg. Only system installers need elevated privileges. Keep the work directory between runs.

The [report checker](../scripts/verify_desktop_tests.py) requires 28 common CTest cases. Windows also requires the three native credential and UI cases and the Windows profile test. Linux adds the three native cases when `MB2_TEST_NATIVE_CREDENTIAL_VAULT=ON`. macOS uses the common suite. Every reported case must run successfully, including any extra tests. Missing cases, duplicates, skips or inconsistent totals stop packaging. Run `python3 -I -B tests/desktop_build_report.py` or `py -3.12 -I -B tests/desktop_build_report.py` to exercise the report checker independently.

After an interrupted setup, rerun the same command. The launchers check for pip inside the private Python environment. If the build fails, check the first error and the date of the test report. Packages from a previous successful run can still exist. Use a new work directory if you move the source tree. SDK upgrades reuse the work directory and keep previous checkouts intact.

## Windows x64 portable build

Start with the [Windows build guide](desktop-build.md#build-on-windows). Run the following in a regular PowerShell window at the repository root. This command produces the portable Windows release. For the per-user setup executable, follow [Optional Windows installer](desktop-build.md#optional-windows-installer).

```powershell
.\build-windows.cmd
```

[build-windows.cmd](../build-windows.cmd) finds the x64 Visual Studio developer environment with vswhere. It selects the bundled CMake and Ninja, and runs [build.py](../scripts/windows/build.py). The [PowerShell bootstrap](../scripts/windows/bootstrap.ps1) installs missing tools via WinGet and can complete an existing Build Tools workload. Installers may request elevation. The launcher sets the execution policy and compiler environment for this process only.

### What gets installed

| Component | Source and location |
| :--- | :--- |
| Python tools | A private virtual environment in `venv` uses PyCryptodome 3.23.0 for the local MegaCrypter fixture and aqtinstall 3.3.0 for the default Qt download. |
| Qt 6.10.1 | The MSVC 2022 x64 kit goes in `qt\6.10.1\msvc2022_64`. It contains qtbase, qtdeclarative, qtsvg, qttools and qttranslations. |
| MEGA SDK | [FetchDependencies.cmake](../cmake/FetchDependencies.cmake) checks out the pinned revision in `sdk-<first 12 commit digits>` and records that directory name in `sdk-directory.txt`. The script applies desktop patches 0002 through 0016 in order and recognizes already applied patches. Existing Qt and vcpkg caches can be reused. Patch 0001 belongs to the separate loopback experiment. |
| vcpkg | The pinned checkout in `vcpkg` bootstraps the package manager. CMake resolves [the manifest](../vcpkg.json) for x64-windows and applies the Crypto++ compatibility overlay. |
| Build | The Release preset uses Ninja in `build`. CMake 3.25 or newer is required. The desktop, external Qt kit, SDK route provider, native credential tests and local MegaCrypter tests are enabled. |

The script prints the working directory at startup. By default it is under `%LOCALAPPDATA%\mb2\`, with a separate subdirectory for each checkout path. Keep it between builds. vcpkg may also reuse its normal binary cache. Allow several GB of space for sources, libraries, temporary builds and packaging. The default Qt download is verified before it replaces an incomplete kit. In that case the previous directory is saved under `qt\6.10.1\incomplete-*`. A kit supplied with `--qt` is checked in place and never replaced.

### Options

| Option | Example | When to use it |
| :--- | :--- | :--- |
| `-j` or `--jobs` | `-j 2` | Limit compiler parallelism. The default is up to four jobs. |
| `--work-dir` | `--work-dir C:\mb2-build` | Use a dedicated short writable directory for the build and dependencies. Keep using the same argument to reuse it. |
| `--qt` | `--qt C:\Qt\6.10.1\msvc2022_64` | Use an existing MSVC x64 kit with the five components above. Point to the directory containing `bin`, `lib`, `plugins` and `qml`. |

### Checks before packaging

1. CTest runs the configured suite with a software Qt backend. It includes local HTTP fixtures, SDK and SmartProxy tests, persistence, the native Windows credential store, desktop flows and translation catalogs. The desktop tests use a temporary capture directory for the rendering checks. The native tests create and remove synthetic credentials. Unset any `MB2_TEST_*` environment variables before starting. The build rejects live test overrides.
2. CMake installs into a fresh staging directory, deploys Qt plugins and checks native DLL dependencies. The [portable packer](../scripts/windows/portable.py) embeds the staged app and runtime using Windows compression. The launcher, application and archive get the version from the manifest.
3. The script runs the **packaged EXE** with `--check-startup` and each language code. It uses a temporary profile, the Windows platform plugin and a PATH restricted to Windows system directories. It checks the exit status and the rendered window, then removes the capture.
4. The builder checks every ZIP entry against the original file and writes a SHA-256 sidecar. The output directory is `out\windows`. The EXE inside the ZIP matches the standalone EXE byte for byte.

To check a ZIP from the repository root, run the following in PowerShell. It selects the most recently written archive.

```powershell
$zip = Get-ChildItem .\out\windows\*.zip | Sort-Object LastWriteTime -Descending | Select-Object -First 1
$expected = (Get-Content -LiteralPath ($zip.FullName + '.sha256') -Raw).Split(' ')[0]
(Get-FileHash -LiteralPath $zip.FullName -Algorithm SHA256).Hash -eq $expected
```

### Troubleshooting

| Symptom | Action |
| :--- | :--- |
| Visual Studio, cl, rc, CMake or Ninja missing | Modify the Visual Studio installation. Check the C++ workload, x64 tools, Windows SDK and CMake tools. Reopen the terminal. |
| Python or pip missing | Check `py -3.12 --version` or `python.exe --version`. Repair the Python installation with pip and venv enabled. |
| Download interrupted | Reconnect and run the same command again. A Qt download is moved into the cache only after extraction succeeds. |
| SDK revision mismatch, patch conflict or invalid CMake cache | SDK updates select a separate checkout automatically. If that checkout has local edits or the CMake cache still refers to another source tree, preserve the old directory and retry with a fresh `--work-dir`. |
| Very long paths or compiler memory errors | Choose a shorter `--work-dir` or lower the job count with `-j 2`. |
| Test failed or skipped | Read `build\Testing\Temporary\LastTest.log` and `build\tests.xml` in the printed work directory. Use a normal signed-in desktop session with the Windows credential store available. |
| EXE in use | Exit the previous copy from the tray, then run the command again. |

Treat any nonzero exit as a failure. Files from an earlier successful build can still be present. The build does not publish artifacts, create releases or change Git settings for the application repository.

## Linux x64 desktop

Start with the [Ubuntu desktop build guide](desktop-build.md#build-on-linux). Run [build-linux.sh](../build-linux.sh) at the repository root as an unprivileged user. On Ubuntu 24.04 the script checks dpkg and uses sudo for APT only when dependencies are missing. The script uses a native x86-64 compiler, the Release CMake preset and the x64-linux-dynamic vcpkg triplet. Keep the checkout and working directory at stable paths. Git, CMake, Qt and vcpkg store absolute paths in their build trees.

### What gets installed

The script writes its tools and build products under `out/linux` by default. Change that directory with `MB2_WORK_DIR`. The usual pip and vcpkg download caches can also be reused across builds.

| Directory | Contents |
| :--- | :--- |
| `venv` | Python environment for CMake, Ninja, aqtinstall and the local MegaCrypter fixture |
| `qt/6.10.1/gcc_64` | Qt, ICU, QML, translations, SVG and the graphics plugins |
| `sdk-<revision>` and `vcpkg` | Pinned Git checkouts. The file `sdk-directory.txt` identifies the active SDK directory. Desktop SDK patches 0002–0016 are checked before application. |
| `build/vcpkg_installed/x64-linux-dynamic` | Libraries for the SDK and the desktop client, including libsecret |
| `build/src/ui` | Development executable `megabasterd2` and desktop test binary |
| `build/Testing/Temporary` | CTest logs. The machine-readable report is `build/tests.xml`. |
| `MegaBasterd2-<version>-Linux-x64.zip` and `.zip.sha256` | Relocatable x86-64 desktop package and checksum |

### Running the Linux ZIP

The target is Ubuntu 24.04 x86-64. A desktop with X11 or Wayland and an unlocked Secret Service keyring is recommended. These runtime packages cover the display plugins on a minimal Ubuntu installation.

```bash
sudo apt update &&
sudo apt install -y unzip ca-certificates fonts-dejavu-core libfontconfig1 libasound2t64 libpulse0 libva-drm2 \
  libgtk-3-0t64 libgssapi-krb5-2 libstdc++6 libgl1 libglx0 libopengl0 libegl1 libdbus-1-3 libglib2.0-0t64 \
  libx11-6 libx11-xcb1 libxrender1 libxext6 libxi6 libxkbcommon0 libxkbcommon-x11-0 \
  libxcb-cursor0 libxcb-icccm4 libxcb-keysyms1 libxcb-shape0 libxcb-xinerama0 \
  libxcb-xkb1 libxcb-image0 libxcb-render-util0 libxcb-randr0 libxcb-shm0 \
  libxcb-sync1 libxcb-xfixes0 libxcb-render0 libwayland-client0 \
  libwayland-cursor0 libwayland-egl1
```

Install `gnome-keyring` if your desktop lacks a Secret Service provider. The optional embedded browser uses `libwebkit2gtk-4.1-0`. Verify and extract the [Linux ZIP](desktop-build.md#2-run-the-linux-desktop-app) without elevated privileges. Run `bin/megabasterd2` inside the extracted folder. The executable locates its own libraries relative to its directory.

### Validation

The default build exercises the SDK, SmartProxy, persistence, the local MegaCrypter server, desktop UI and translations. The [packager](../scripts/package_linux.py) extracts the ZIP to a temporary path with spaces and a non-ASCII character. It checks ELF dependencies and runtime paths, creates a video with the bundled FFmpeg, verifies its metadata with FFprobe and runs the extracted application with `--check-startup` in English and every catalog language. It publishes the local ZIP and checksum only after these checks pass. These offscreen tests do not establish that the system tray, notifications or hardware rendering work on a particular desktop.

The optional native tests exercise synthetic credentials and queues. To run them, start a session with an unlocked Secret Service collection and use the following command.

```bash
MB2_TEST_NATIVE_CREDENTIAL_VAULT=ON bash build-linux.sh
```

The tests use synthetic entries. No MEGA login is needed. The script fails on skipped tests. Without a usable keyring, manually queued links may only be available in the current session. Re-entering the same source with the same destination and temporary folder lets the client reuse verified blocks. A watched TXT stays in place if its links cannot be saved securely.

### Troubleshooting

| Symptom | Action |
| :--- | :--- |
| Qt cannot find ICU or a platform plugin | Rerun `bash build-linux.sh` to check the Ubuntu packages and Qt kit. Check `ldd out/linux/qt/6.10.1/gcc_64/plugins/platforms/libqxcb.so` for missing libraries. |
| The app exits with a display error | Launch it from a graphical session with X11 or Wayland. The build only sets offscreen rendering inside the test process. |
| The keyring is unavailable | Check that your desktop starts a Secret Service provider on the session D-Bus. Unlock the default collection. Run the native tests as that user. |
| Dependency revision or patch mismatch | Use a fresh `MB2_WORK_DIR` so edits in the earlier dependency checkouts are preserved. |
| Compiler terminated due to memory pressure | Retry with `MB2_JOBS=2` or `MB2_JOBS=1`. |
| WSL build is slow | Work inside the Linux filesystem and check that build tools come from Linux paths. |
| A test fails | Read `out/linux/build/Testing/Temporary/LastTest.log` and `out/linux/build/tests.xml` for the failing scenario. |

## Test timeouts and local servers

CTest limits how long a test process may run. These limits do not control real downloads. A timeout ends the test and blocks packaging. The current limits for `desktop.legacy_file`, `desktop.streaming`, `desktop.download.waits` and `megacrypter.protocol` are 60, 120, 120 and 225 seconds respectively.

To diagnose a slow machine, configure with `-DMB2_NO_TEST_TIMEOUTS=ON` or set the environment variable `MB2_NO_TEST_TIMEOUTS=ON` before running the build script. Reconfigure with the option off and the variable unset to restore deadlines. This removes CTest and child process watchdogs. Network simulations and assertions retain their own timing. Stop a stalled run with Ctrl+C. The manual Mac workflow also offers this switch and retains its separate job deadline.

From the work directory, rerun the affected tests with their output visible. Use the same Qt environment as the build script.

```bash
ctest --test-dir build -V -R 'desktop[.](legacy_file|proxy_list|streaming|download[.]waits)|megacrypter[.]protocol'
```

The Python fixtures bind to 127.0.0.1 on ephemeral ports and avoid reverse DNS during server setup. No MEGA account is required. Check the last server, route or checkpoint message and the first exception. A bind error can indicate local network restrictions. An assertion or a child process crash requires investigation even if a longer run passes. Record the test name and elapsed time. Remove private data before sharing logs.

## Build the desktop on your own Mac

Follow [Build on macOS](desktop-build.md#build-on-macos). Use `MB2_JOBS=2 bash build-macos.sh` to reduce peak memory. A dedicated work path set with `export MB2_WORK_DIR="$HOME/mb2-$(uname -m)"` keeps dependency checkouts and compiler output outside the source directory. Use a fresh path after changing architecture.

- If Apple Clang reports missing `std::stop_token` or `std::stop_source` in proxy or streaming headers, check that you have the updated source including `core/cancellation.hpp` and both desktop components. The project selects its portable implementation when libc++ lacks these types. Rebuild from the same commit throughout.
- If compilation finishes but no ZIP appears, check CTest first. See [test timeouts](#test-timeouts-and-local-servers). A failed manual run can include the `macos-test-diagnostics` artifact. After tests pass, check Qt deployment, the extracted bundle signature and the offscreen startup check for each language. A previous ZIP in the work directory may belong to another run.
- If the script times out waiting for Apple tools, finish the installation dialog and rerun `bash build-macos.sh`. Check `xcrun --sdk macosx --show-sdk-path`. If you use full Xcode, check **Xcode → Settings → Locations → Command Line Tools**.
- If the build stops during configuration, check the first failed port under `vcpkg/buildtrees` inside the work directory and the log path printed by vcpkg. Keep the work directory for the next run.
- For test failures, inspect `build/tests.xml` and `build/Testing/Temporary/LastTest.log` inside the work directory. To report a problem, include the commit, `uname -m`, `sw_vers`, `xcrun clang --version` and the first error. Omit account data, private links and credentials.
- If the script reports `Verified` but the visible app fails, open the extracted folder in Terminal and run `./MegaBasterd2.app/Contents/MacOS/megabasterd2` to see startup diagnostics. Check that you opened the newly extracted app for the correct architecture. Remove private details before sharing logs.
- The [manual workflow](../.github/workflows/macos.yml) invokes the same script. A queued job with no build steps has not compiled any source. Check the job annotations before retrying.

</div>
