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

## Desktop features

- General proxy profiles support HTTP, HTTPS, SOCKS5 with remote DNS and SOCKS4a (optional user ID only). **Test** checks HTTPS access to mega.nz before you save or apply a profile. A saved password is used only for the unchanged server, port, user and protocol. The test does not affect SmartProxy rankings.
- **Misc** uses libcurl with or without a proxy for updates, mail, feeds, DLC requests and HTTP automation. Select **ALL** to apply the general proxy to every category. SmartProxy still takes priority for eligible download and streaming data.
- In SmartProxy, use **Test mega.nz** to check HTTPS access through saved proxies. Set 1–100 simultaneous checks (default 20). Results show elapsed time, HTTP or cURL errors and skipped routes (—). Cancel at any time and keep completed results for ranking and export. Interrupted checks do not penalize proxies. **Export proxies ✓** saves passing endpoints without passwords or changes to your list. Checks update the same reliability score and cooldowns used by downloads. Only real transfers contribute bandwidth measurements. A successful check does not guarantee available quota.
- **Test mega.nz** skips blocked routes before assigning workers by default. Turn on **Test blocked proxies** to include failed and suspended routes in the same run. This preference is saved. HTTP 509 quota waits are always respected. Green indicates a working route, red a proxy failure and amber a quota wait. HTTP 429 and server errors are reported separately.
- Timeouts and interrupted connections back off exponentially from 10 seconds for previously working routes or 30 seconds for new ones, capped at the configured block duration. DNS failures, refused connections, access denials and HTTP 407 use the full duration. Two independent HTTP 407 rejections suspend automatic retries (∞). Correct the credentials, run a successful manual check or reset the ranking to clear a suspension.
- [Preview an external Qt translation](docs/desktop-build.md#preview-a-translation) for one session in **Settings → General → Load translation** or with `--translation`.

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

Build on your own Mac with macOS 14 or later, Xcode and Homebrew. The build targets the Mac's native architecture and writes to `out/macos-arm64/` or `out/macos-x86_64/`.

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
