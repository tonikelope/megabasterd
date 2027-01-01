"""Build, test and package the Windows x64 desktop application. Run via build-windows.cmd."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
QT = "6.10.1"
KIT = "msvc2022_64"
ARCHIVES = ["qtbase", "qtdeclarative", "qtsvg", "qttools", "qttranslations"]
SDK_PATCHES = (
    "0002-public-download-route-provider",
    "0003-bounded-download-ranges",
    "0004-explicit-account-proxy",
    "0005-verified-download-checkpoints",
    "0006-service-retry-after",
    "0007-live-transfer-slot-window",
    "0008-upload-checkpoints",
    "0009-reconnect-cloudraid-ranges",
    "0010-renew-cloudraid-urls",
    "0011-routed-data-timeouts",
    "0012-general-proxy-protocols",
    "0013-legacy-folder-files",
    "0014-preserve-process-umask",
    "0015-transfer-activity",
    "0016-native-connection-defaults",
)


def run(*command, **kwargs):
    print(">", subprocess.list2cmdline([str(x) for x in command]), flush=True)
    subprocess.run(command, cwd=kwargs.pop("cwd", ROOT), check=True, **kwargs)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def setup_tools(work, supplied_qt):
    """Use a private Python environment, including the interpreter used by CTest."""
    python = work / "venv/Scripts/python.exe"
    probe = "import pip, sys; sys.exit(sys.prefix == sys.base_prefix or sys.version_info[:2] != (3, 12))"
    if not python.is_file() or subprocess.run(
            [python, "-I", "-c", probe], stderr=subprocess.DEVNULL).returncode:
        run(sys.executable, "-I", "-m", "venv", work / "venv")
        run(python, "-I", "-c", probe)
    packages = {"pycryptodome": "3.23.0"}
    if not supplied_qt:
        packages["aqtinstall"] = "3.3.0"
    for package, version in packages.items():
        check = (f"from importlib.metadata import version; "
                 f"raise SystemExit(version('{package}') != '{version}')")
        if subprocess.run([python, "-I", "-c", check], stderr=subprocess.DEVNULL).returncode:
            run(python, "-I", "-m", "pip", "install", "--disable-pip-version-check",
                f"{package}=={version}", cwd=work)
    run(python, "-I", "-c", "from Crypto.Cipher import AES")
    qt = supplied_qt or work / "qt" / QT / KIT
    required = ("bin/qmake.exe", "bin/windeployqt.exe", "bin/lrelease.exe",
                "bin/Qt6Svg.dll", "qml/QtQuick/Controls/qmldir", "plugins/platforms/qwindows.dll",
                "plugins/platforms/qoffscreen.dll", "translations/qtbase_es.qm", "lib/Qt6Core.lib")

    def validate_kit(path):
        for name in required:
            require((path / name).is_file(), f"Incomplete Qt kit, missing {path / name}")
        version = subprocess.check_output([path / "bin/qmake.exe", "-query", "QT_VERSION"], text=True).strip()
        require(version == QT, f"Expected Qt {QT} MSVC x64, found {version}")

    if not supplied_qt and any(not (qt / name).is_file() for name in required):
        # A failed download should never become the kit used by the next build.
        with tempfile.TemporaryDirectory(dir=work) as temporary:
            run(python, "-I", "-m", "aqt", "install-qt", "windows", "desktop", QT,
                "win64_" + KIT, "-O", temporary, "--archives", *ARCHIVES, cwd=work)
            candidate = Path(temporary) / QT / KIT
            validate_kit(candidate)
            qt.parent.mkdir(parents=True, exist_ok=True)
            if qt.exists():
                backup = Path(tempfile.mkdtemp(prefix="incomplete-", dir=qt.parent)) / KIT
                qt.rename(backup)
                print(f"Saved incomplete Qt kit at {backup}", flush=True)
            candidate.rename(qt)
    validate_kit(qt)
    return python, qt


def dependencies(work):
    run("cmake", f"-DMB2_DEPENDENCIES_DIR={work.as_posix()}", "-P", "cmake/FetchDependencies.cmake")
    sdk = work / (work / "sdk-directory.txt").read_text(encoding="ascii").strip()
    for name in SDK_PATCHES:
        patch = ROOT / "third_party/mega-sdk" / (name + ".patch")
        apply = ["git", "-C", sdk, "apply"]
        if subprocess.run([*apply, "--reverse", "--check", patch], stderr=subprocess.DEVNULL).returncode:
            run(*apply, "--check", patch)
            run(*apply, patch)
    vcpkg = work / "vcpkg"
    os.environ.update(VCPKG_ROOT=str(vcpkg), VCPKG_DISABLE_METRICS="1")
    if not (vcpkg / "vcpkg.exe").is_file():
        run("cmd.exe", "/d", "/c", "bootstrap-vcpkg.bat", "-disableMetrics", cwd=vcpkg)
    return sdk


def compile_and_test(work, jobs, python, qt, sdk):
    build = work / "build"
    os.environ.update(PATH=str(qt / "bin") + os.pathsep + os.environ["PATH"],
                      VCPKG_MAX_CONCURRENCY=str(jobs), VCPKG_BUILD_TYPE="release")
    git = Path(shutil.which("git")).resolve()
    bundled = git.parents[1] / "usr/bin/openssl.exe"
    openssl = bundled if bundled.is_file() else shutil.which("openssl.exe")
    require(openssl, "Proxy tests require OpenSSL. Install the full Git for Windows distribution.")
    run("cmake", "--preset", "release", "-B", build,
        "-DBUILD_TESTING=ON", f"-DMB2_TEST_OPENSSL={Path(openssl).as_posix()}",
        f"-DMB2_SDK_SOURCE={sdk.as_posix()}", f"-DVCPKG_ROOT={work.as_posix()}/vcpkg",
        f"-DCMAKE_PREFIX_PATH={qt.as_posix()}", f"-DPython3_EXECUTABLE={python.as_posix()}",
        "-DVCPKG_TARGET_TRIPLET=x64-windows", "-DMB2_BUILD_DESKTOP=ON", "-DMB2_EXTERNAL_QT=ON",
        "-DMB2_ENABLE_SDK_ROUTE_PROVIDER=ON", "-DMB2_TEST_NATIVE_CREDENTIAL_VAULT=ON",
        "-DMB2_TEST_MEGACRYPTER=ON")
    run("cmake", "--build", build, "--parallel", str(jobs))
    env = dict(os.environ, QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               QSG_RHI_BACKEND="software", QML_IMPORT_PATH=str(qt / "qml"))
    report = build / "tests.xml"
    ctest = ["ctest", "--test-dir", build, "--no-tests=error", "--output-on-failure"]
    with tempfile.TemporaryDirectory(dir=work, prefix="ui-check-") as captures:
        env["MB2_DESKTOP_CAPTURE_DIR"] = captures
        run(*ctest, "--output-junit", report, env=env)
    run(python, "-I", "-B", ROOT / "scripts/verify_desktop_tests.py", report, "ON")
    return build


def check_startup(exe, scratch):
    # No developer Qt installation or SDK DLL directory on PATH.
    windows = Path(os.environ["SystemRoot"])
    env = dict(os.environ, PATH=os.pathsep.join(map(str, (windows / "System32", windows))),
               QT_QPA_PLATFORM="windows", QT_QPA_DISABLE_MESSAGE_BOX="1",
               QT_FORCE_STDERR_LOGGING="1", QT_LOGGING_TO_CONSOLE="1")
    locales = ["en"] + sorted(p.stem.removeprefix("megabasterd2_")
                              for p in (ROOT / "src/ui/i18n").glob("megabasterd2_*.ts"))
    # Use the existing FFprobe check to exercise long Unicode paths and
    # verify that extraction and cleanup also work beyond MAX_PATH.
    with tempfile.TemporaryDirectory(prefix="mb2-") as work:
        temp = Path(work) / ("Álbum 目录-" + "x" * max(0, 140 - len(work)))
        temp.mkdir()
        for index, locale in enumerate(locales, 1):
            print(f"Checking portable startup {index}/{len(locales)} ({locale})", flush=True)
            capture = scratch / f"{locale}.png"
            env["MB2_STARTUP_CAPTURE"] = str(capture)
            launch_env = dict(env, TMP=str(temp), TEMP=str(temp)) if locale == "en" else env
            result = subprocess.run([exe, "--check-startup", locale], cwd=exe.parent, env=launch_env,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            log = result.stdout.decode("utf-8", errors="replace")
            require(result.returncode == 0 and capture.is_file() and capture.stat().st_size
                    and not re.search(r"qrc:|error|failed|unable to assign|cannot load", log, re.I),
                    f"Portable startup failed for {locale} ({result.returncode}):\n{log}")
            capture.unlink()
        require(not any(temp.iterdir()), "Portable startup left temporary files")
    print(f"Portable startup passed in {len(locales)} languages.", flush=True)


def digest(stream):
    result = hashlib.sha256()
    for block in iter(lambda: stream.read(1024 * 1024), b""):
        result.update(block)
    return result.hexdigest()


def file_digest(path):
    with path.open("rb") as stream:
        return digest(stream)


def package(build, python, installer):
    version = json.loads((ROOT / "vcpkg.json").read_text(encoding="utf-8"))["version-string"]
    output = ROOT / "out/windows"
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as temp:
        scratch = Path(temp)
        stage = scratch / "stage"
        run("cmake", "--install", build, "--config", "Release", "--prefix", stage)
        notices = stage / "share/licenses/megabasterd2"
        for name in ("mega-sdk.txt", "LGPL-3.0-Qt.txt", "Qt-NOTICE.txt", "openssl.txt", "libsodium.txt", "WebView2.txt", "FFmpeg-NOTICE.txt"):
            require((notices / name).is_file(), f"Missing runtime notice: {name}")
        if installer:
            run(installer, "/Q", f"/DReleaseVersion={version}", f"/DStage={stage}",
                f"/DOutput={scratch}", ROOT / "scripts/windows/setup.iss")
            setup = scratch / f"MegaBasterd2-{version}-Windows-x64-Setup.exe"
            require(setup.is_file(), "Missing Windows installer")
        exe = scratch / "MegaBasterd2.exe"
        run(python, "-I", "-B", ROOT / "scripts/windows/portable.py", stage, exe, version,
            ROOT / "src/ui/assets/app-spade.ico")
        check_startup(exe, scratch)
        archive = scratch / f"MegaBasterd2-{version}-Windows-x64.zip"
        entries = {exe.name: exe, "LICENSE": ROOT / "LICENSE"}
        entries.update({(Path("licenses") / p.relative_to(notices)).as_posix(): p for p in sorted(notices.rglob("*")) if p.is_file()})
        with zipfile.ZipFile(archive, "w", zipfile.ZIP_DEFLATED) as bundle:
            for name, file in entries.items():
                bundle.write(file, name)
        with zipfile.ZipFile(archive) as bundle:
            require(bundle.namelist() == list(entries), "Unexpected ZIP entries")
            for name, file in entries.items():
                with bundle.open(name) as packed:
                    require(digest(packed) == file_digest(file), f"ZIP mismatch for {name}")
        checksum = archive.with_suffix(".zip.sha256")
        checksum.write_text(f"{file_digest(archive)}  {archive.name}\n", encoding="ascii")
        files = [exe, archive, checksum]
        if installer:
            setup_hash = setup.with_suffix(".exe.sha256")
            setup_hash.write_text(f"{file_digest(setup)}  {setup.name}\n", encoding="ascii")
            files.extend([setup, setup_hash])
        for file in files:
            file.replace(output / file.name)
            print(output / file.name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qt", type=Path, help=f"existing Qt {QT} MSVC x64 kit instead of downloading it")
    parser.add_argument("--work-dir", type=Path, help="dedicated short local path for tools and build files")
    parser.add_argument("-j", "--jobs", type=int, default=min(4, os.cpu_count() or 1),
                        help="parallel compile jobs (default up to 4)")
    parser.add_argument("--installer", action="store_true", help="also build a per-user installer with Inno Setup 6.7+")
    args = parser.parse_args()
    installer = None
    if args.installer:
        installer = shutil.which("ISCC.exe") or next((path for base in (
            Path(os.environ["LOCALAPPDATA"]) / "Programs", Path(os.environ["ProgramFiles(x86)"]))
            if (path := base / "Inno Setup 6" / "ISCC.exe").is_file()), None)
        require(installer, "Install Inno Setup 6.7 or later to use --installer.")
    require(sys.platform == "win32" and sys.maxsize > 2**32 and sys.version_info[:2] == (3, 12),
            "Use 64-bit Python 3.12 on Windows x64.")
    require(args.jobs > 0, "Choose at least one compile job.")
    for tool in ("git", "cl", "rc", "cmake", "ctest", "ninja"):
        require(shutil.which(tool), f"Missing {tool}. Check Windows prerequisites in README.md.")
    require(os.environ.get("VSCMD_ARG_TGT_ARCH") == "x64", "Run build-windows.cmd for an x64 developer shell.")
    require(os.environ.get("VCToolsRedistDir"), "Install the MSVC x64 redistributable files in Visual Studio.")
    require(not any(k.startswith("MB2_TEST_") for k in os.environ), "Unset MB2_TEST_* live test overrides.")
    for key in list(os.environ):
        if key == "MB2_NO_TEST_TIMEOUTS":
            continue
        if key.startswith(("QT_", "QML_", "QML2_", "QSG_", "MB2_", "CTEST_")):
            del os.environ[key]
    tag = hashlib.sha256(str(ROOT).casefold().encode()).hexdigest()[:10]
    work = (args.work_dir or Path(os.environ["LOCALAPPDATA"]) / "mb2" / tag).resolve()
    require(not (work / ".git").exists() and work != ROOT,
            "Choose a separate working directory outside the source checkout.")
    work.mkdir(parents=True, exist_ok=True)
    print("Working directory:", work, flush=True)
    version = subprocess.check_output(["cmake", "--version"], text=True).splitlines()[0]
    match = re.match(r"cmake version (\d+)\.(\d+)", version)
    require(match and tuple(map(int, match.groups())) >= (3, 25), "CMake 3.25 or newer is required.")
    print(version, flush=True)
    python, qt = setup_tools(work, args.qt.resolve() if args.qt else None)
    sdk = dependencies(work)
    build = compile_and_test(work, args.jobs, python, qt, sdk)
    package(build, python, installer)


if __name__ == "__main__":
    try:
        main()
    except (OSError, RuntimeError, subprocess.SubprocessError) as error:
        sys.exit(f"Build failed: {error}")
