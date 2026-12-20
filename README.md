<p align="center">
  <img src="src/ui/assets/brand.png" width="680" alt="MegaBasterd2 by Tonikelope (again)">
</p>

<h2 align="center"><strong>More MEGA. More BASTERD than ever!</strong></h2>
<p align="center">Windows x64 &nbsp; / &nbsp; Linux x64 &nbsp; / &nbsp; Docker x64 + ARM64 &nbsp; / &nbsp; macOS (preview) &nbsp; / &nbsp; C++23 &nbsp; / &nbsp; Qt Quick</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPLv3-007ec6?style=flat-square" alt="License: GNU GPL v3"></a>
  <img src="https://img.shields.io/badge/status-active_development-007ec6?style=flat-square" alt="Status: active development">
</p>

<p align="center">
  <a href="docs/getting-started.md">Installation</a> &nbsp; / &nbsp;
  <a href="docs/features.md">Features</a> &nbsp; / &nbsp;
  <a href="docs/docker.md">Docker for NAS and VPS</a>
</p>

## Build from source

<div align="justify">

[Download the source ZIP](https://github.com/tonikelope/megabasterd/archive/refs/heads/master.zip) or use your clone. Run the command for your system from the extracted source folder. The desktop scripts install missing tools, build, run local tests and verify the package. The first build downloads dependencies. You do not need a MEGA account.

### Windows x64

[Build the portable ZIP and optional installer on Windows](docs/desktop-build.md#build-on-windows)

Run `.\build-windows.cmd`. Add `--installer` for the setup EXE. WinGet installs missing prerequisites and may prompt for approval. Packages go to `out/windows/`.

### Linux x64

[Build and verify the ZIP on Ubuntu 24.04](docs/desktop-build.md#build-on-linux)

Run `bash build-linux.sh` as your regular user. On Ubuntu 24.04 the script uses sudo to install missing packages. The ZIP and its SHA-256 checksum go to `out/linux/`.

### Linux ARM64 for Docker

[Cross-compile the ARM64 package and check startup](docs/docker.md#build-the-arm64-docker-package-from-source)

Use an x86-64 Linux host with Docker. Build the Linux x64 ZIP from the same revision first. The cross-build uses its shared resources and writes the ARM64 ZIP to `docker/dist/`.

### macOS preview

[Build and open the app on Apple Silicon or Intel](docs/desktop-build.md#build-on-macos)

On macOS 14 or later, run `bash build-macos.sh` from the source folder. The script installs missing prerequisites, builds, runs tests and verifies the ZIP. Approve Homebrew and Apple prompts when asked. The build targets the Mac's native architecture and writes to `out/macos-arm64/` or `out/macos-x86_64/`.

You can also [build on a hosted Mac from your fork](docs/desktop-build.md#build-macos-in-a-fork-with-github-actions). Choose Apple Silicon or Intel and download the verified ZIP and checksum from the manual run.

### Extra build help
[Build options, package verification and troubleshooting](docs/build.md)

</div>

<p align="center">
<img width="411" height="90" alt="coffee" src="https://github.com/user-attachments/assets/0ff8dfae-0805-42bc-8058-f41b924f3c33" />
<img width="200" height="200" alt="ethereum_toni" src="https://github.com/user-attachments/assets/a6e5a722-b82e-46ef-b410-b32c6b283e50" />
</p>

<h2 align="center">Credits</h2>

<p align="center">
  © tonikelope Solutions S.L.<br>
  MegaBasterd2 is not an official MEGA application. It uses the <a href="https://github.com/meganz/sdk">official MEGA SDK</a> with local patches.<br>
  You must comply with <a href="https://mega.io/terms">MEGA’s Terms of Service</a> when using MegaBasterd2.
</p>
