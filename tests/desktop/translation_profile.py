"""Exercise local translation consent and fallback across real process boundaries."""
from pathlib import Path
import subprocess
import sys
import tempfile

smoke, lrelease = sys.argv[1:]


def compile_qm(path, source, value):
    ts = path.with_suffix(".ts")
    ts.write_text(f'<TS version="2.1" language="it_IT"><context><name>Main</name>'
                  f'<message><source>{source}</source><translation>{value}</translation></message>'
                  '</context></TS>', encoding="utf-8")
    subprocess.run([lrelease, "-silent", ts, "-qm", path], check=True)


with tempfile.TemporaryDirectory() as directory:
    profile = Path(directory) / "Prova ñ.ini"
    source = profile.with_suffix(".ini.source.qm")
    saved = profile.with_suffix(".ini.translation.qm")

    def run(action, target=profile):
        subprocess.run([smoke, "--translation-profile", target, action], check=True, timeout=12)

    compile_qm(profile.with_suffix(".ini.fallback.qm"), "Transfers", "fallback")
    compile_qm(source, "New download", "first")
    run("preview")
    run("empty")
    run("save")
    source.unlink()
    run("first")
    run("empty", profile.with_name("other.ini"))
    compile_qm(source, "New download", "second")
    run("override")
    run("first")
    run("save")
    run("second")
    compile_qm(source, "Unrelated app", "unrelated")
    run("reject")
    for data in (b"", b"broken", saved.read_bytes()[:-3], b"x" * (16 * 1024 * 1024 + 1)):
        source.write_bytes(data)
        run("reject")
    run("second")
    compile_qm(source, "New download", "replacement")
    for mode in ("changed", "corrupt", "missing"):
        if mode == "changed":
            saved.write_bytes(source.read_bytes())
        elif mode == "corrupt":
            saved.write_bytes(b"corrupt")
        else:
            saved.unlink()
        run("recover")
        run("empty")
        run("save")
    for action in ("forget", "language", "reset"):
        run("save")
        run(action)
        assert not saved.exists() and source.is_file()
        run("empty")
