# Docker on a NAS or VPS (preview)

<div align="justify">

[Back to the README](../README.md)

- [Deploy with Docker Compose](#deploy-with-docker-compose)
- [Browser access and files](#browser-access-and-files)
- [Stop or upgrade](#stop-or-upgrade)
- [Build the ARM64 Docker package from source](#build-the-arm64-docker-package-from-source)

## Deploy with Docker Compose

Run the Linux desktop on **x86-64 or ARM64** in a browser with [Docker Compose](../docker/compose.yaml) and KasmVNC. One private desktop is shared by all connected browsers. Anyone with access can control the app and its accounts. Use a trusted, single-user host with Docker Engine and Compose v2 or newer.

Use the `docker/` directory from the matching source tag, including its hidden `.dockerignore` file. Run the commands from the repository root. The host needs Bash, OpenSSL, Docker Engine with Compose v2 and access to GitHub and Ubuntu package servers. Verify `docker compose version` and `id -u` first.

1. Check the Docker server with `docker info --format '{{.Architecture}}'`. Download the matching [MegaBasterd2 package](https://github.com/tonikelope/megabasterd/releases) and verify its SHA-256 against the release notes. The same Compose file builds for the server CPU and checks the executable architecture. The ARM64 ZIP targets this Ubuntu 24.04 container. A 32-bit ARM NAS is unsupported.

   | Docker server | ZIP suffix |
   | --- | --- |
   | x86_64 / amd64 | Linux-x64.zip |
   | aarch64 / arm64 | Linux-arm64.zip |

2. Run the following on the Linux host as UID 1000. Use a dedicated profile volume, never an existing desktop profile. The container runs as UID 1000 and needs write access to the downloads directory and read access to both secret files.

```bash
(
set -e
cd docker || exit 1
case "$(docker info --format '{{.Architecture}}')" in
  x86_64|amd64) arch=x64 ;;
  aarch64|arm64) arch=arm64 ;;
  *) echo "Unsupported Docker architecture"; exit 1 ;;
esac
shopt -s nullglob
packages=("$HOME/Downloads"/MegaBasterd2-*-Linux-"$arch".zip)
if (( ${#packages[@]} != 1 )); then
  echo "Expected exactly one matching ZIP in Downloads. Check the directory and architecture."
  exit 1
fi
cp "${packages[0]}" app.zip || exit 1
mkdir -p downloads uploads
umask 077
test -s web_password || openssl rand -hex 16 > web_password || exit 1
test -s keyring_password || openssl rand -hex 32 > keyring_password || exit 1
chmod 600 web_password keyring_password || exit 1
docker compose config -q || exit 1
docker compose up -d --build
)
```

The setup block runs in a subshell. For the remaining Compose commands, enter the `docker` directory with `cd docker`.

## Browser access and files

From your computer, run `ssh -N -L 5800:127.0.0.1:5800 user@nas` with your SSH login. Open **http://127.0.0.1:5800/** and sign in as **mb2** using the contents of `docker/web_password`. Skip SSH if the browser runs on the Docker host. Keep the port on loopback. The internal HTTP connection is unencrypted.

Set TZ=Europe/Madrid in docker/.env and recreate the container to use that time zone in diagnostic timestamps. The default is UTC.

On Linux SMB/CIFS destinations, downloads use local profile cache space for incomplete files, then copy verified data to the share before final publication. Allow room for active downloads on the profile volume or choose a separate local temporary folder in Settings. The share must support exclusive rename or hard links. Keep it mounted before starting or resuming downloads. If a mount changes during transfer, reconnect it before retrying. Linux keeps resumable blocks under `$XDG_CACHE_HOME/megabasterd2` (normally `~/.cache/megabasterd2`) when staging automatically for SMB.

New profiles default to `/downloads` when the mount is writable. For an existing profile, check Settings → Downloads. The folder button opens PCManFM inside the browser desktop. To access files from another device, share the host downloads directory through your NAS. Put upload sources in `docker/uploads` on the host and select them under `/uploads` (read-only). File pickers browse the container, not the browser device.

In Firefox, click the link box in **New download** and press **Ctrl+V** to paste local text directly. Clipboard Up and Clipboard Seamless are enabled by default. Firefox forwards text on paste without polling your clipboard.

## Troubleshooting partial downloads on a NAS

If a new download works with a different temporary folder, inspect the recovery directory as the **container user**. A writable destination alone does not establish that the app can safely reopen decrypted data.

Completed downloads follow the destination filesystem's creation policy. The bundled container starts with `umask 077`. A default ACL on the download directory can grant group access without relaxing permissions on the profile. A setgid directory alone selects the group but does not grant access. CIFS servers and mount options may impose their own modes. Existing completed files are left untouched.

1. Pause transfers. Check the user and destination inside the container with `docker compose exec megabasterd2 sh -c 'id && ls -ldn /downloads'`. This Compose setup uses UID 1000 and `/downloads`. Other images may use `/output`, another UID or a different service name. Substitute the actual paths and user. Check the host ACL as well. A bind mount uses the host filesystem's permission rules.
2. Use `ls -ldn` on the affected hidden `.megabasterd2-*.mctemp` directory if it exists. An inherited ACL can turn a requested `0700` into `0770`. The app can remove a newly rejected empty directory immediately. Check inherited permissions on the dataset even if there is no directory left.
3. Prefer a private persistent temporary directory. If every group with access to your download and temporary locations is trusted, you can enable **Settings → Downloads → Allow group access to decrypted partial downloads**. This applies to every recovery folder, including existing jobs. Group members may be able to read, modify or delete partial data. The app still requires the correct owner and rejects permissions for others, symbolic links and multiply linked recovery files. Do not grant `0777` or run as root to bypass an ownership error. Check group membership after a container or host migration.
4. Retry the original queued download after correcting permissions. A new temporary folder affects new jobs. Existing jobs keep their saved paths. Keep the same profile and volume mappings when recreating the container. A temporary folder in `/tmp` is lost on recreation. For a separate persistent volume, mount it at a stable path such as `/partials`, give the app user access and select it inside the app. Cross-volume publication needs free space on both volumes.
5. On SMB/CIFS, also check the local profile cache described above. Keep its parent directory private and writable by the app user. If storage is offline or access was revoked, restore the original mount and permissions before retrying cleanup. Avoid manually removing the receipt file or moving individual partial files.

## Stop or upgrade

Closing the browser leaves the app running. The browser desktop is a preview. Live transfers during a container restart have not been tested. Pause transfers before stopping the container with `docker compose stop`. Resume with `docker compose start`. To upgrade, run `docker compose stop`, replace `app.zip` with the verified ZIP for the same architecture and run `docker compose up -d --build` from the same directory. Check `docker compose ps` and `docker compose logs --tail=50`. Keep the profile volume and both password files backed up securely. Do not use `docker compose down -v` unless you intend to delete the profile.

## Build the ARM64 Docker package from source

Use a Git clone checked out at the target release tag. The script uses `git archive HEAD`, so a downloaded source ZIP alone is insufficient. On a Linux x86-64 workstation with Python 3, Git, Bash, tar and Docker Engine, run the following from the repository root. Build the matching x64 ZIP first using the [Linux desktop build instructions](desktop-build.md#build-on-linux) or use the verified release ZIP. The cross-build uses its Qt file list and license notices. All executable files come from the ARM64 build, Qt kit and FFmpeg archive. The script builds the committed source at HEAD in a disposable Ubuntu container. Set `JOBS` to limit compiler parallelism.

```bash
version=$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["version-string"])') &&
JOBS=6 bash docker/build-arm64.sh "$HOME/Downloads/MegaBasterd2-$version-Linux-x64.zip" &&
sha256sum "docker/dist/MegaBasterd2-$version-Linux-arm64.zip"
```

For a local x64 build, replace the input path with `"$PWD/out/linux/MegaBasterd2-$version-Linux-x64.zip"`. The cross-build checks the package structure. Test startup on the target architecture separately.

Copy the resulting ZIP to the ARM64 server as `docker/app.zip` and follow the setup above, skipping the release download and copy.

</div>
