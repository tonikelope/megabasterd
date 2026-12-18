"""Reuse the matching release's Qt file list and notices, never its executables."""
import json
from pathlib import Path
import shutil
import subprocess
import zipfile

version = json.loads(Path("src/vcpkg.json").read_text())["version-string"]
base = f"MegaBasterd2-{version}-Linux-"
qt = Path("qt/6.10.1/gcc_arm64")
app = Path("app")


def copy(source, relative):
    dest = app / relative
    dest.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, dest)


with zipfile.ZipFile("x.zip") as archive:
    for name in archive.namelist():
        prefix, rel = name.split("/", 1)
        if prefix != base + "x64" or Path(rel).is_absolute() or ".." in Path(rel).parts:
            raise ValueError(f"Expected the official {base}x64 ZIP")
        if rel.startswith(("lib/libQt", "qml/", "plugins/")) or (
                rel.startswith("lib/libicu") and rel.endswith(".73")):
            if "wayland" not in rel:  # KasmVNC runs X11
                copy(qt / rel, rel)
        elif rel.startswith("licenses/") or rel == "bin/qt.conf":
            (app / rel).parent.mkdir(parents=True, exist_ok=True)
            (app / rel).write_bytes(archive.read(name))

copy("sys/usr/lib/aarch64-linux-gnu/libcurl.so.4", "lib/libcurl.so.4")
copy("build/src/ui/megabasterd2", "bin/megabasterd2")
copy("src/LICENSE", "LICENSE")
shutil.copytree("build/src/ui/media", app / "bin/media", dirs_exist_ok=True)
subprocess.run(["aarch64-linux-gnu-strip", "app/bin/megabasterd2"], check=True)
subprocess.run(["patchelf", "--set-rpath", "$ORIGIN/../lib", "app/bin/megabasterd2"], check=True)
archive_path = Path("/output") / f"{base}arm64.zip"
with zipfile.ZipFile(archive_path, "w", zipfile.ZIP_DEFLATED, compresslevel=5) as out:
    for path in sorted(app.rglob("*")):
        if path.is_file():
            with path.open("rb") as stream:
                header = stream.read(20)
            if header.startswith(b"\x7fELF") and header[18:20] != b"\xb7\x00":
                raise ValueError(f"Non-ARM64 ELF: {path}")
            out.write(path, base + "arm64/" + str(path.relative_to(app)))

with zipfile.ZipFile(archive_path) as bundle:
    if bundle.read(f"{base}arm64/LICENSE") != Path("src/LICENSE").read_bytes():
        raise RuntimeError("Packaged LICENSE differs from the project license")
