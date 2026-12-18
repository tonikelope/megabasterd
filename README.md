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

## Build from source

<div align="justify">

Choose your platform and follow its setup guide before running the build command from the repository root.

### Windows x64

[Windows prerequisites](docs/desktop-build.md#build-on-windows)

```powershell
.\build-windows.cmd
```

The portable EXE and ZIP are in `out\windows\`. To build the installer as well, install Inno Setup 6.7.3 and run `.\build-windows.cmd --installer`.

### Linux x64

[Ubuntu 24.04 prerequisites](docs/desktop-build.md#build-on-linux)

```bash
bash build-linux.sh
```

The ZIP and its SHA-256 checksum are in `out/linux/`.

### Linux ARM64 for Docker

[ARM64 cross-build guide](docs/docker.md#build-the-arm64-docker-package-from-source)

On an x86-64 Linux host with Docker, build the Linux x64 ZIP first. Then run the following command from the same checkout.

```bash
bash docker/build-arm64.sh "$PWD/out/linux/MegaBasterd2-1.0.18-Linux-x64.zip"
```

The ARM64 ZIP is in `docker/dist/`.

### macOS preview

[macOS prerequisites for Apple Silicon and Intel](docs/desktop-build.md#build-on-macos)

```bash
bash build-macos.sh
```

The build writes to `out/macos-arm64/` or `out/macos-x86_64/`, depending on the Mac.

[Build options, package verification and troubleshooting](docs/build.md)

</div>

<h2 align="center">Credits</h2>

<p align="center">
  © tonikelope Solutions S.L.<br>
  MegaBasterd2 is not an official MEGA application. It uses the <a href="https://github.com/meganz/sdk">official MEGA SDK</a> with local patches.<br>
  You must comply with <a href="https://mega.io/terms">MEGA’s Terms of Service</a> when using MegaBasterd2.
</p>
