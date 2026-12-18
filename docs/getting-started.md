# Getting started

<h2 align="center"><strong>More MEGA. More BASTERD than ever!</strong></h2>
<p align="center">Windows x64 &nbsp; / &nbsp; Linux x64 &nbsp; / &nbsp; Docker x64 + ARM64 &nbsp; / &nbsp; macOS (preview) &nbsp; / &nbsp; C++23 &nbsp; / &nbsp; Qt Quick</p>

<p align="center">
  <a href="../LICENSE"><img src="https://img.shields.io/badge/license-GPLv3-007ec6?style=flat-square" alt="License: GNU GPL v3"></a>
  <img src="https://img.shields.io/badge/status-active_development-007ec6?style=flat-square" alt="Status: active development">
</p>

<div align="justify">

[Build from source](../README.md) · [User guide](features.md) · [Docker guide](docker.md)

The original Java edition remains available on [legacy-java](https://github.com/tonikelope/megabasterd/tree/legacy-java).

## Quick start

For Windows x64, choose **Windows-x64-Setup.exe** for a per-user installation with a stable Start menu shortcut, or **Windows-x64.zip** for portable use. Exit any running instance from the tray first. Both editions use the same local profile.

Download the matching package from [GitHub Releases](https://github.com/tonikelope/megabasterd/releases). Run the installer or extract the ZIP into a new folder. For **Windows portable**, open `MegaBasterd2.exe`. On **Linux**, run `bin/megabasterd2` from the extracted directory and keep the other folders alongside it. For **macOS**, follow the [native preview instructions](desktop-build.md#build-on-macos).

- **Download** — Choose **New download** or press `Ctrl+L`. Paste links or a block of text, review the selection and start the queue.
- **Upload** — Import your accounts in **MegaDoctor**. Drop files or a folder onto **Transfers → Uploads** and review the destination.
- **Find a result** — Open **History** to locate a file, copy its link or retry a transfer. For uploads, you can jump to the destination account.

> [!IMPORTANT]
> New uploads create public links by default. Anyone with the link can read the content. Turn this off in **Settings → Uploads** or **New upload** before uploading private files.


### Updates

MegaBasterd2 checks [GitHub Releases](https://github.com/tonikelope/megabasterd/releases) in the background on startup. A yellow **About** button indicates a new stable MegaBasterd2 release. Open **About** to check manually or download the update.

The installed Windows edition downloads the matching setup program to **Downloads** and runs it after confirmation. The updater checks the file size and SHA-256 against GitHub release metadata. If only a ZIP is available, the installed edition waits for the matching setup program.

The Windows x64 portable launcher and extracted Linux x64 desktop package can install updates in a writable location. Keep the original launcher name on Windows and the package directory name on Linux. Windows uses the system tar utility and Linux requires `unzip`. The app checks the ZIP size and SHA-256 against GitHub's release metadata and tests startup with a temporary profile. Finish pending tasks, then choose **Install and restart**. The previous executable or Linux directory stays alongside the installation with a `.previous-<version>` suffix. Keep personal files outside the Linux package directory.

On macOS and source builds, **Open release** takes you to GitHub. For containers, [rebuild the Docker image](docker.md) with the matching package.

</div>

## Credits

<p align="center">
  © tonikelope Solutions S.L.<br>
  MegaBasterd2 is not an official MEGA application. It uses the <a href="https://github.com/meganz/sdk">official MEGA SDK</a> with local patches.<br>
  You must comply with <a href="https://mega.io/terms">MEGA’s Terms of Service</a> when using MegaBasterd2.
</p>
