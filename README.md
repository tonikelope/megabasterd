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
  <a href="docs/getting-started.md">Installation and updates</a> &nbsp; / &nbsp;
  <a href="docs/features.md">User guide</a> &nbsp; / &nbsp;
  <a href="docs/docker.md">Docker for NAS and VPS</a>
</p>

## Features

- Use a connected MEGA account for downloads and streaming. In **Settings → Downloads**, review and revoke MegaCrypter session permissions for individual HTTPS domains. All domains start without access.
- Play public MEGA and MegaCrypter files in an external player using a local HTTP link. Each video gets a separate player URL. Seek across split files and adjust the shared read-ahead buffer in **Streaming**.
- Save named HTTP and SOCKS5 proxy profiles in **Settings → General**. Select downloads, uploads, MegaDoctor, streaming and miscellaneous services independently, or enable all five at once. Apply changes without restarting or interrupting active transfers. SmartProxy can independently route public download and streaming data.
- SmartProxy switches to an eligible proxy when the direct download quota runs out. The proxy list shows which exits hit HTTP 509 and counts down to their next attempt.
- Recover verified MEGA and MegaCrypter blocks after a restart. If the system cannot save the link, re-add the same source with the same destination and temporary folder. Uploads keep the latest confirmed SDK progress for recovery.
- Select completed uploads and downloads in **History** to copy their available public links together.

## Build from source

<div align="justify">

Start with the guide for your build machine. Each desktop guide covers installing the tools, cloning the repository, building the app and checking the package. The first build downloads dependencies. You do not need a MEGA account.

### Windows x64

[Build the portable ZIP and optional installer on Windows](docs/desktop-build.md#build-on-windows)

Use Git, Python 3.12 x64 and Visual Studio 2026 or Build Tools with Desktop development with C++. Install Inno Setup 6.7.3 only if you want the installer. Packages go to `out/windows/`.

### Linux x64

[Install the Ubuntu 24.04 dependencies, build and verify the ZIP](docs/desktop-build.md#build-on-linux)

Install the system packages first, then build as your regular user. The ZIP and its SHA-256 checksum go to `out/linux/`.

### Linux ARM64 for Docker

[Cross-compile the ARM64 package and check startup](docs/docker.md#build-the-arm64-docker-package-from-source)

Use an x86-64 Linux host with Docker. Build the Linux x64 ZIP from the same revision first. The cross-build uses its shared resources and writes the ARM64 ZIP to `docker/dist/`.

### macOS preview

[Build and open the app on Apple Silicon or Intel](docs/desktop-build.md#build-on-macos)

There is no Mac binary in the 1.0.21 release. Build on your own Mac with macOS 14 or later, Xcode and Homebrew. The build targets the Mac's native architecture and writes to `out/macos-arm64/` or `out/macos-x86_64/`.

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
