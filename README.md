<p align="center">
  <img src="src/ui/assets/brand.png" width="680" alt="MegaBasterd2 by Tonikelope (again)">
</p>

<p align="center"><strong>More MEGA. More BASTERD than ever!</strong></p>
<p align="center">Windows x64 &nbsp; / &nbsp; Linux x64 &nbsp; / &nbsp; Docker x64 + ARM64 &nbsp; / &nbsp; macOS (preview) &nbsp; / &nbsp; 2.0.14 &nbsp; / &nbsp; C++23 &nbsp; / &nbsp; Qt Quick</p>

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPLv3-007ec6?style=flat-square" alt="License: GNU GPL v3"></a>
  <img src="https://img.shields.io/badge/status-active_development-007ec6?style=flat-square" alt="Status: active development">
</p>

<div align="justify">

**MegaBasterd2** is a desktop app for downloading from MEGA and MegaCrypter, uploading files across MEGA accounts and browsing your drives in one place.

The original Java edition remains available on [legacy-java](https://github.com/tonikelope/megabasterd/tree/legacy-java).

## Contents

- [Quick start](#quick-start)
- [Features](#features)
- [Docker on a NAS or VPS](#docker-on-a-nas-or-vps)
- [Build from source](#build-from-source)
- [Documentation](#documentation)
- [Credits](#credits)

## Quick start

Download the matching MegaBasterd2 ZIP from [GitHub Releases](https://github.com/tonikelope/megabasterd/releases). Extract it into a new folder. On **Windows**, open `MegaBasterd2.exe`. On **Linux**, run `bin/megabasterd2` from the extracted directory and keep the other folders alongside it. For **macOS**, follow the [native preview instructions](docs/desktop-build.md#build-on-macos).

- **Download** — Choose **New download** or press `Ctrl+L`. Paste links or a block of text, review the selection and start the queue.
- **Upload** — Import your accounts in **MegaDoctor**. Drop files or a folder onto **Transfers → Uploads** and review the destination.
- **Find a result** — Open **History** to locate a file, copy its link or retry a transfer. For uploads, you can jump to the destination account.


</div>

> [!IMPORTANT]
> New uploads create public links by default. Anyone with the link can read the content. Turn this off in **Settings → Uploads** or **New upload** before uploading private files.

<div align="justify">


## Features

| Area | What you can do |
| :--- | :--- |
| [Downloads](docs/features.md#downloads-and-folders) | Extract MEGA and MegaCrypter links, open DLC containers, select files in a folder tree or watch a folder for TXT link lists. |
| [SmartProxy](docs/features.md#smartproxy) | Download ranges in parallel. See which proxies are delivering data, review failures and cooldowns, and export working routes. Rankings persist across restarts and can be reset in Settings. |
| [Uploads](docs/features.md#uploads-and-automatic-allocation) | Choose a destination or let MegaDoctor find space. Distribute large folders, split individual files and send an optional SHA-1 checksum with the first part. |
| [Transfers](docs/features.md#transfers-and-queue-recovery) | See sizes, progress and speeds per transfer. Monitor both directions from the tray, reorder jobs and pause individual transfers. |
| [MegaDoctor](docs/features.md#megadoctor-accounts-and-files) | Import accounts and cached file trees. Export selected or filtered accounts to an encrypted file. Permanently delete selected items with confirmation or review the contents before emptying a single account. Search across drives, manage public links, review allocation exclusions, open an account in a private browser window and read selected Mail.tm inboxes together. |
| [Reports and video](docs/features.md#uploads-and-automatic-allocation) | Review resolution, HDR and audio tracks before uploading. Copy file details and links, export a UTF-8 report or attach a metadata TXT file. |
| [Split and join](docs/features.md#split-and-join-files) | Work with large files locally or join downloaded parts automatically. If a SHA-1 check fails, the app keeps the parts, the checksum and the joined file. |
| [Automation](docs/features.md#automation) | Run a local command when a transfer queue finishes or the download quota is reached. Send webhooks for completed transfers, account checks and searches. |
| [Desktop](docs/features.md#desktop-history-and-preferences) | Switch languages, themes and zoom without restarting. Use tray notifications, review previous attempts and export preferences as a ZIP. |

## Docker on a NAS or VPS

The browser-based desktop is available as a Docker preview for x86-64 and ARM64. The guide covers Compose, browser access, persistent storage, upgrades and the ARM64 cross-build. [Read the Docker guide](docs/docker.md).

## Build from source

See the [Windows](docs/desktop-build.md#build-on-windows), [Linux](docs/desktop-build.md#build-on-linux) and [macOS](docs/desktop-build.md#build-on-macos) instructions for prerequisites, build commands and package verification.

## Documentation

- [User guide and common questions](docs/features.md)

## Credits

MegaBasterd2 is licensed under the [GNU GPL v3](LICENSE). Release ZIPs for Windows x64, Linux x64 and Linux ARM64 include the project license alongside the third-party notices.

Created by [tonikelope](https://github.com/tonikelope). The brand and About illustrations build on the original MegaBasterd artwork.

</div>

<p align="center">
  MegaBasterd2 is not an official MEGA application. It uses the <a href="https://github.com/meganz/sdk">official MEGA SDK</a> with local patches.<br>
  You must comply with <a href="https://mega.io/terms">MEGA’s Terms of Service</a> when using MegaBasterd2.
</p>
