<p align="center">
  <img src="src/ui/assets/brand.png" width="680" alt="MegaBasterd2 by Tonikelope (again)">
</p>

<div align="justify">

## Build from source

Use the platform guide to install prerequisites. Run the commands from the repository root.

| Target | Build command | Guide |
| --- | --- | --- |
| Windows x64 | `.\build-windows.cmd --installer` | [Windows prerequisites](docs/desktop-build.md#build-on-windows) |
| Linux x64 | `bash build-linux.sh` | [Linux prerequisites](docs/desktop-build.md#build-on-linux) |
| Linux ARM64 for Docker | `bash docker/build-arm64.sh /absolute/path/to/the/Linux-x64.zip` | [ARM64 cross-build](docs/docker.md#build-the-arm64-docker-package-from-source) |
| macOS preview | `bash build-macos.sh` | [macOS prerequisites](docs/desktop-build.md#build-on-macos) |

On Windows, the default command builds the portable ZIP. Add `--installer` to build the Setup EXE as well. The ARM64 build runs in Docker on an x86-64 system and needs the Linux x64 ZIP from the same version.

See [build outputs, tests and troubleshooting](docs/build.md) and [building the Docker image](docs/docker.md).

[Install and update](docs/getting-started.md) · [User guide](docs/features.md)

</div>
