"""Build the portable Windows x64 executable from a clean CMake installation.

Run with Python in a Visual Studio x64 developer prompt. No Qt build tree,
credentials, customer files or signing keys belong in the input directory.
"""
from pathlib import Path
import argparse
import ctypes as c
import re
import subprocess
import tempfile


def resource_version(version):
    match = re.fullmatch(r"([0-9]+)\.([0-9]+)\.([0-9]+)(?:-beta\.([0-9]+))?", version)
    if not match or any(int(part) > 65535 for part in match.groups("0")):
        raise ValueError("Expected major.minor.patch or major.minor.patch-beta.N with 16-bit components")
    return ",".join(str(int(part)) for part in match.groups("0"))


def package(source, output, version, icon):
    if not (source / "bin/megabasterd2.exe").is_file() or not (source / "plugins/platforms/qwindows.dll").is_file():
        raise ValueError("Missing executable or Qt platform plugin")
    if output.exists() or output.is_relative_to(source):
        raise ValueError("Choose a fresh executable path outside the installation")
    version_numbers = resource_version(version)
    cabinet = c.WinDLL("cabinet.dll", use_last_error=True)
    pointer, size = c.c_void_p, c.c_size_t
    cabinet.CreateCompressor.argtypes = [c.c_ulong, pointer, c.POINTER(pointer)]
    cabinet.Compress.argtypes = [pointer, pointer, size, pointer, size, c.POINTER(size)]
    cabinet.CloseCompressor.argtypes = [pointer]
    compressor = pointer()
    if not cabinet.CreateCompressor(5, None, c.byref(compressor)):  # COMPRESS_ALGORITHM_LZMS
        raise c.WinError(c.get_last_error())
    with tempfile.TemporaryDirectory(prefix="mb2-package-") as tmp:
        build = Path(tmp)
        (build / "portable.ico").write_bytes(icon.read_bytes())
        resources = [f'''1 ICON "portable.ico"
1 VERSIONINFO
FILEVERSION {version_numbers}
PRODUCTVERSION {version_numbers}
FILEOS 0x40004
FILETYPE 1
BEGIN
 BLOCK "StringFileInfo"
 BEGIN
  BLOCK "040904B0"
  BEGIN
   VALUE "CompanyName", "Tonikelope"
   VALUE "FileDescription", "MegaBasterd2"
   VALUE "ProductName", "MegaBasterd2"
   VALUE "ProductVersion", "{version}"
   VALUE "FileVersion", "{version}"
  END
 END
 BLOCK "VarFileInfo"
 BEGIN
  VALUE "Translation", 0x409, 1200
 END
END''']
        items, dirs = [], set()
        try:
            for path in sorted(source.rglob("*")):
                if path.is_symlink() or not path.resolve().is_relative_to(source):
                    raise ValueError("Unexpected link in the installation")
                if path.is_dir():
                    continue
                relative = path.relative_to(source)
                if relative.parts[0] not in ("bin", "plugins", "qml", "share"):
                    raise ValueError(f"Unexpected installation entry {relative}")
                if not re.fullmatch(r"[a-zA-Z0-9._+/ -]+", relative.as_posix()):
                    raise ValueError(f"Unexpected package path {relative}")
                dirs.update(p.as_posix() for p in relative.parents if p != Path("."))
                content = path.read_bytes()
                if len(content) > 256 * 1024 * 1024:
                    raise ValueError("Package entry too large")
                index = len(items) + 100
                name = f"data{index}.bin"
                if content:
                    required = size()
                    cabinet.Compress(compressor, content, len(content), None, 0, c.byref(required))
                    if not required.value:
                        raise c.WinError(c.get_last_error())
                    packed = c.create_string_buffer(required.value)
                    if not cabinet.Compress(compressor, content, len(content), packed, len(packed), c.byref(required)):
                        raise c.WinError(c.get_last_error())
                    (build / name).write_bytes(packed.raw[:required.value])
                else:
                    (build / name).write_bytes(b"0")
                resources.append(f'{index} RCDATA "{name}"')
                items.append(f'    {{L"{relative.as_posix()}", {index}, {len(content)}}},')
        finally:
            cabinet.CloseCompressor(compressor)
        (build / "portable.rc").write_text("\n".join(resources) + "\n", encoding="ascii")
        directories = [f'    L"{s}",' for s in sorted(dirs, reverse=True)]
        (build / "portable_files.inc").write_text("\n".join([
            f'constexpr wchar_t version[] = L"{version}";',
            "constexpr Item files[] = {", *items, "};", "constexpr const wchar_t* directories[] = {",
            *directories, "};", ""]), encoding="ascii")
        subprocess.run(["rc.exe", "/nologo", "portable.rc"], cwd=build, check=True)
        subprocess.run(["cl.exe", "/nologo", "/W4", "/WX", "/O2", "/MT", "/EHsc", "/std:c++20",
                        "/DUNICODE", "/D_UNICODE", "/D_WIN32_WINNT=0x0A00", "/I.", "/utf-8",
                        str(Path(__file__).with_name("portable.cpp").resolve()), "portable.res",
                        "/link", "/SUBSYSTEM:WINDOWS", "/DYNAMICBASE", "/NXCOMPAT", "/HIGHENTROPYVA",
                        "/OUT:" + str(output), "cabinet.lib", "user32.lib", "gdi32.lib", "ole32.lib", "shell32.lib", "uuid.lib"], cwd=build, check=True)
    print(f"Packaged {len(items)} files, {output.stat().st_size} bytes")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("version")
    parser.add_argument("icon", type=Path)
    args = parser.parse_args()
    package(args.source.resolve(), args.output.resolve(), args.version, args.icon)
