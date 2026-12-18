"""Build a relocatable Linux ZIP and check the extracted files without the build environment."""

import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile


ROOT = Path(__file__).resolve().parents[1]


def dynamic_tags(path):
    return subprocess.check_output(["readelf", "-d", path], text=True, env=dict(os.environ, LC_ALL="C"))


def package_files(stage):
    # ZIP extractors disagree on symlinks. Emit each library once under the
    # SONAME that its clients request, with the original file permissions.
    entries = {}
    for path in sorted(stage.rglob("*")):
        target = path.resolve(strict=True)
        if not target.is_relative_to(stage):
            raise RuntimeError(f"Outside the installation tree: {path}")
        if path.is_dir() or (path.is_symlink() and path.parent == stage / "lib"):
            continue
        name = path.relative_to(stage)
        notices = Path("share/licenses/megabasterd2")
        if name.is_relative_to(notices):
            name = Path("licenses") / name.relative_to(notices)
        if path.parent == stage / "lib":
            match = re.search(r"\(SONAME\).*\[([^/\]]+)\]", dynamic_tags(path))
            if not match or not match[1].startswith("lib"):
                raise RuntimeError(f"Missing library name for {path}")
            name = name.with_name(match[1])
        if name in entries or not target.is_file():
            raise RuntimeError(f"Invalid or duplicate package entry: {name}")
        entries[name] = target
    return entries


def verify_links(app, env):
    libraries = app / "lib"
    checked = 0
    for path in app.rglob("*"):
        if not path.is_file():
            continue
        with path.open("rb") as stream:
            if stream.read(4) != b"\x7fELF":
                continue
        media = path.parent == app / "bin/media"
        # video_metadata.cpp isolates the FFmpeg tools in their own process.
        child = dict(env, LD_LIBRARY_PATH=str(path.parent)) if media else env
        tags = dynamic_tags(path)
        for search in re.findall(r"\((?:RUNPATH|RPATH)\).*\[(.*?)\]", tags):
            for entry in search.split(":"):
                dest = Path(entry.replace("$ORIGIN", str(path.parent))).resolve()
                if not entry.startswith("$ORIGIN") or not dest.is_relative_to(app):
                    raise RuntimeError(f"Nonportable runtime path in {path}: {entry}")
        result = subprocess.run(["ldd", "-r", path], env=child, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, check=True).stdout
        for line in result.splitlines():
            if "not found" in line or "undefined symbol" in line:
                raise RuntimeError(f"{path.name}: {line.strip()}")
            match = re.match(r"\s*(\S+) => (.+) \(0x", line)
            if match:
                name, location = match.groups()
                expected = (path.parent if media else libraries) / name
                resolved = Path(location).resolve()
                if resolved == expected:
                    continue
                # A plugin examined on its own can load a system library via
                # D-Bus or X11 before Qt requests the same SONAME. The app
                # itself must pick the shipped copies, as must every Qt client.
                system = resolved.is_relative_to("/usr/lib") or resolved.is_relative_to("/lib")
                standalone = media or path == app / "bin/megabasterd2"
                if name.startswith("libQt6") or (expected.exists() and (standalone or not system)):
                    raise RuntimeError(f"{path.name} resolved {name} outside the package: {location}")
        checked += 1
    print(f"Checked runtime dependencies of {checked} ELF files", flush=True)


def verify(archive, temporary, system_libs):
    destination = temporary / "ZIP test ñ"
    subprocess.run(["unzip", "-q", archive, "-d", destination], check=True)
    app = destination / archive.stem
    for name in ("bin/megabasterd2", "bin/qt.conf", "qml/QtQuick/Controls/qmldir",
                 "plugins/platforms/libqxcb.so", "plugins/platforms/libqwayland.so",
                 "plugins/platforms/libqoffscreen.so", "plugins/wayland-shell-integration/libxdg-shell.so",
                 "plugins/imageformats/libqsvg.so", "plugins/tls/libqopensslbackend.so",
                 "licenses/mega-sdk.txt", "licenses/Qt-NOTICE.txt",
                 "licenses/FFmpeg-NOTICE.txt"):
        if not (app / name).is_file():
            raise RuntimeError(f"Missing package entry: {name}")
    if (app / "LICENSE").read_bytes() != (ROOT / "LICENSE").read_bytes():
        raise RuntimeError("Packaged LICENSE differs from the project license")
    home = temporary / "profile"
    home.mkdir(mode=0o700)
    env = dict(PATH=os.defpath, HOME=str(home), XDG_RUNTIME_DIR=str(home), LC_ALL="C.UTF-8",
               QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software")
    if system_libs:
        env["LD_LIBRARY_PATH"] = system_libs
    verify_links(app, env)
    tools = app / "bin/media"
    media_env = dict(env, LD_LIBRARY_PATH=str(tools))
    sample = home / "sample.mp4"
    subprocess.run([tools / "ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=s=128x72",
                    "-frames:v", "1", "-c:v", "mpeg4", sample], env=media_env, check=True, timeout=30)
    info = subprocess.check_output([tools / "ffprobe", "-v", "error", "-of", "json", "-show_streams", sample],
                                   env=media_env, timeout=30)
    video = json.loads(info)["streams"][0]
    if (video["codec_name"], video["width"], video["height"]) != ("mpeg4", 128, 72):
        raise RuntimeError("Unexpected packaged FFprobe result")
    languages = ["en"] + sorted(p.stem.removeprefix("megabasterd2_")
                                for p in (ROOT / "src/ui/i18n").glob("megabasterd2_*.ts"))
    for language in languages:
        print(f"Checking desktop startup in {language}", flush=True)
        subprocess.run([app / "bin/megabasterd2", "--check-startup", language],
                       env=env, cwd=home, timeout=60, check=True)


def main(work, system_libs):
    version = json.loads((ROOT / "vcpkg.json").read_text())["version-string"]
    if not re.fullmatch(r"[0-9][0-9a-zA-Z.-]*", version):
        raise ValueError("Invalid version")
    with tempfile.TemporaryDirectory(dir=work, prefix="package-") as directory:
        temporary = Path(directory)
        stage = temporary / "install"
        subprocess.run(["cmake", "--install", work / "build", "--strip", "--prefix", stage], check=True)
        archive = temporary / f"MegaBasterd2-{version}-Linux-x64.zip"
        with zipfile.ZipFile(archive, "x", zipfile.ZIP_DEFLATED, compresslevel=5) as bundle:
            for name, path in package_files(stage).items():
                bundle.write(path, Path(archive.stem) / name)
            bundle.write(ROOT / "LICENSE", Path(archive.stem) / "LICENSE")
        verify(archive, temporary, system_libs)
        with archive.open("rb") as stream:
            digest = hashlib.file_digest(stream, "sha256").hexdigest()
        checksum = archive.with_suffix(".zip.sha256")
        checksum.write_text(f"{digest}  {archive.name}\n")
        archive.replace(work / archive.name)
        checksum.replace(work / checksum.name)
        print(f"Native Linux build passed. Package at {work / archive.name}")


if __name__ == "__main__":
    main(Path(sys.argv[1]).resolve(strict=True), sys.argv[2])
