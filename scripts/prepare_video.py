"""Stage the pinned native FFmpeg tools. No Java installation is required."""
import argparse
import hashlib
from pathlib import Path
import tempfile
import urllib.request
import zipfile


VERSION = "8.0.1-1.5.13"
SHA256 = {
    "macosx-arm64": "57b4cb109b60e246e0d55734bf83c9883bf9424df42816fa06af945549dba094",
    "macosx-x86_64": "87ada23333d9bbb392e47ae52f5fbf41a4a6fd10817b18dd081a2f3f7dc9e956",
    "windows-x86_64": "cb570de36a555156e22cac3ddb21be9051e6b3df05142a29445773ea0e7fedb9",
    "linux-x86_64": "01da6cce8fb8686abd4a0be940edafcc199255cc97b37b28c49d4f696c1d9ef3",
    "linux-arm64": "2810546c9c82154ba9a389cdbdb1135db138604b04735806caa8b3cd5211aa50",
}
LIBS = {"avcodec": 62, "avdevice": 62, "avfilter": 11, "avformat": 62, "avutil": 60,
        "swresample": 6, "swscale": 9}


def runtime_files(target):
    if target == "windows-x86_64":
        return ["ffprobe.exe", "ffmpeg.exe", *(f"{name}-{abi}.dll" for name, abi in LIBS.items())]
    if target.startswith("macosx-"):
        return ["ffprobe", "ffmpeg", *(f"lib{name}.{abi}.dylib" for name, abi in LIBS.items()),
                "libatomic.1.dylib"]
    return ["ffprobe", "ffmpeg", *(f"lib{name}.so.{abi}" for name, abi in LIBS.items()),
            *(["libasound.so.2"] if target == "linux-arm64" else ["libdrm.so.2", "libva.so.2", "libva-drm.so.2"])]


def archive_for(target, cache):
    name = f"ffmpeg-{VERSION}-{target}.jar"
    relative = f"org/bytedeco/ffmpeg/{VERSION}/{name}"
    destination = cache / name
    for candidate in (destination, Path.home() / ".m2/repository" / relative):
        if candidate.is_file() and hashlib.sha256(candidate.read_bytes()).hexdigest() == SHA256[target]:
            return candidate
    cache.mkdir(parents=True, exist_ok=True)
    with urllib.request.urlopen(f"https://repo.maven.apache.org/maven2/{relative}", timeout=90) as response:
        payload = response.read(40 * 1024 * 1024)
    if hashlib.sha256(payload).hexdigest() != SHA256[target]:
        raise SystemExit(f"Unexpected SHA-256 for {name}")
    with tempfile.TemporaryDirectory(dir=cache) as tmp:
        download = Path(tmp) / name
        download.write_bytes(payload)
        download.replace(destination)
    return destination


def prepare(target, cache, output):
    # Extract only the explicit runtime files. Keep JNI and the Java runtime
    # out of the installation. Never unpack arbitrary paths from the archive.
    names = runtime_files(target)
    output.mkdir(parents=True, exist_ok=True)
    if output.is_symlink() or any(p.is_symlink() or not p.is_file() or p.name not in names
                                  for p in output.iterdir()):
        raise SystemExit(f"Unexpected files or links in {output}")
    with zipfile.ZipFile(archive_for(target, cache)) as archive, tempfile.TemporaryDirectory(dir=output.parent) as tmp:
        for name in names:
            data = archive.read(f"org/bytedeco/ffmpeg/{target}/{name}")
            final = output / name
            if final.is_file() and final.read_bytes() == data and (target.startswith("windows") or final.stat().st_mode & 0o100):
                continue
            staged = Path(tmp) / name
            staged.write_bytes(data)
            staged.chmod(0o755)
            staged.replace(final)
    print(f"Verified FFmpeg and FFprobe {VERSION} for {target}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("target", choices=SHA256)
    parser.add_argument("cache", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    prepare(args.target, args.cache, args.output)
