"""Validate the application messages against the Qt sources without touching the catalogs or user settings."""
from collections import Counter, defaultdict
from itertools import combinations
import unicodedata
from pathlib import Path
import argparse
import shutil
import subprocess
import tempfile
import re
import xml.etree.ElementTree as ET


# Exact semantic regressions in the indicated context. Synonyms outside these
# cases belong in the reviewers' report rather than in a replacement table.
forbidden = {
    ("de_DE", "Main", "General"): r"Generalsekretär",
    ("de_DE", "ProxyPage", "Working proxies"): r"Arbeitsvertreter",
    ("de_DE", "DoctorNodeDialog", "Destination account"): r"Rechnung",
    ("sv_SE", "AccountList", "Hide password"): r"Hybla",
    ("sv_SE", "mb2::desktop::TransferController", "Running"): r"springa",
    ("it_IT", "Main", "Appearance"): r"^Aspetto$",
    ("it_IT", "Main", "Uploads"): r"^Caricamenti$",
    ("it_IT", "mb2::desktop::DesktopPreferences", "System default"): r"Predefinito\b",
    ("it_IT", "AccountList", "Show password"): r"^Mostra\b",
    ("es", "Main", "Testing proxy…"): r"Testeando",
    ("zh_CN", "MailInboxDialog", "Next"): "邮箱",
    ("zh_TW", "MailInboxDialog", "Next"): "信箱",
}

# The label must communicate both universal scope and successful completion.
# Each pair contains stems or accepted alternatives, not an entire translation.
success = {
    "af_ZA": ("alle", "suksesvol"), "bg_BG": ("всички", "успеш"),
    "ca_ES": ("totes", "correctament|sense errors"), "cs_CZ": ("všech", "úspěš|bez chyb"),
    "da_DK": ("alle", "uden fejl|vellykket"), "de_DE": ("alle", "erfolgreich|fehlerfrei|ohne Fehler"),
    "el_GR": ("όλες", "επιτυχ|χωρίς σφάλματα"), "es": ("todas", "correctamente|sin errores|con éxito"),
    "fi_FI": ("kaikk", "onnistu|virheittä"), "fr_FR": ("tous", "réussi|sans erreur|avec succès"),
    "gd_GB": ("gach|uile", "soirbheachail"), "gl_ES": ("todas", "correctamente|sen erros|con éxito"),
    "hu_HU": ("összes|minden", "sikeres|hiba nélkül"), "it_IT": ("tutti", "senza errori|correttamente|successo|buon fine"),
    "ja_JP": ("すべて|全て|全転送", "正常|成功"), "lt_LT": ("visus|visiems", "sėkming"),
    "nb_NO": ("alle", "uten feil|vellykket"), "nl_NL": ("alle", "geslaagd|succesvol|zonder fout"),
    "pl_PL": ("wszystk", "pomyśln|bez błędów"), "pt_BR": ("todas", "sucesso|sem erros|êxito"),
    "pt_PT": ("todas", "sucesso|sem erros|êxito"), "ru_RU": ("всех|все", "успеш|без ошибок"),
    "sk_SK": ("všetk", "úspeš|bez chýb"), "sv_SE": ("alla", "utan fel|lyckats"),
    "ta_IN": ("அனைத்து|எல்லா", "வெற்றி"), "tr_TR": ("tüm|bütün", "başarı|hatasız"),
    "uk_UA": ("всіх|усіх|всі|усі", "успіш|без помилок"), "vi_VN": ("tất cả|mọi", "thành công"),
    "zh_CN": ("所有|全部", "成功|无误"), "zh_TW": ("所有|全部", "成功|無誤"),
}

# Keep the token itself even where it is immediately followed by a local suffix.
technical = re.compile(r"\.megadoctor|\.part|GitHub|JDownloader|DLC|Mail\.tm|mail\.tm|GET|processed|TXT|SDK|HTTP")
number = re.compile(r"\d+")
candidates = []


def review_catalog(code, translations):
    related = defaultdict(set)
    for (context, source), target in translations.items():
        related[source].add(target)
        assert not any(unicodedata.category(c) in {"Cc", "Cs"} and c != "\n" for c in target), (code, source)
        assert not re.search(r"[\ufeff\u202a-\u202e\u2066-\u2069]|%L\d|%n", target), (code, source)
        assert not Counter(technical.findall(source)) - Counter(technical.findall(target)), (code, source, target)
        # Japanese often writes 'one' as 1, but significant numeric limits may not disappear.
        missing = Counter(number.findall(source)) - Counter(number.findall(target))
        assert not missing, (code, source, missing)
        assert source.count("%") == target.count("%"), (code, source, target)
        assert not source.startswith(" / ") or target.startswith(" / "), (code, source, target)
        if source in {"Connection timeout (1–120 s)", "Block failed proxies for (1–3600 s)"}:
            assert re.search(r"1–(?:120|3600)\s*[^\d\s)）]", target), (code, source, target)
        invalid = forbidden.get((code, context, source))
        if invalid:
            assert not re.search(invalid, target, re.I), (code, context, source, target)
        if source == "Exit when all transfers finish successfully":
            assert all(re.search(part, target, re.I) for part in success[code]), (code, source, target)
        if code == "it_IT" and re.search(r"\baccounts?\b", source, re.I):
            assert not re.search(r"\b(conti|conto|contabile)\b", target, re.I), (code, source, target)
        ratio = 0.19 if code.startswith(("zh", "ja")) else 0.50
        if len(source) >= 48 and len(target) < len(source) * ratio:
            candidates.append((code, "short", context, source, target))
        if len(source) >= 18 and source == target:
            candidates.append((code, "unchanged", context, source, target))
        if re.search(r"Ã.|Â |â€", target):
            candidates.append((code, "encoding", context, source, target))
    for source, values in related.items():
        if len(values) > 1 and source not in {"Cancel", "Remove", "Next"}:
            candidates.append((code, "different contexts", source, sorted(values)))
    for context, group in (
        ("QueueView", ("Downloads", "Uploads")),
        ("QueueView", ("Keep parts", "Delete parts")),
        ("QueueView", ("Pause", "Resume", "Cancel")),
        ("AccountList", ("Signed in", "Signed out")),
        ("AccountList", ("Show password", "Hide password")),
        ("AccountList", ("Include in automatic allocation", "Exclude from automatic allocation")),
        ("AccountPage", ("Create public link", "Revoke public link")),
        ("AccountPage", ("Create public links", "Revoke public links")),
        ("DoctorTree", ("Expand all", "Collapse all")),
        ("MailInboxDialog", ("Previous", "Next", "Previous mailbox", "Next mailbox")),
        ("Main", ("Pause uploads", "Resume uploads", "Pause downloads", "Resume downloads")),
        ("Main", ("Start streaming", "Stop streaming")),
        ("Main", ("Dark", "Light")),
        ("Main", ("Zoom in", "Zoom out")),
        ("Main", ("Import settings", "Export settings")),
        ("mb2::desktop::DesktopTray", ("Show", "Hide", "Quit")),
        ("mb2::desktop::AccountController", ("Files", "Folders")),
        ("mb2::desktop::UploadQueue", ("Files", "Folders")),
        ("mb2::desktop::ProxyController", ("Service errors", "Proxy errors")),
        ("mb2::desktop::TransferController", ("Paused", "Held", "Frozen", "Cancelled", "Failed", "Complete")),
    ):
        for a, b in combinations(group, 2):
            assert translations[context, a].strip().casefold() != translations[context, b].strip().casefold(), (code, context, a, b)


ui = Path(__file__).resolve().parents[2] / "src/ui"
codes = set("""af_ZA bg_BG ca_ES cs_CZ da_DK de_DE el_GR en es fi_FI fr_FR gd_GB gl_ES hu_HU
               it_IT ja_JP lt_LT nb_NO nl_NL pl_PL pt_BR pt_PT ru_RU sk_SK sv_SE ta_IN tr_TR
               uk_UA vi_VN zh_CN zh_TW""".split())
reserved = re.compile(r"%\d+|SID|SHA-1|MiB|\.sha1|MegaDoctor|SmartProxy|MegaCrypter|MegaBasterd2|MEGA|BASTERD|Ctrl\+L|"
                      r"#https://|\*\.json|HTTP CONNECT|HTTPS CONNECT|HTTPS|SOCKS4/4a|SOCKS5|socks5h://|DNS")
paths = {p.stem.removeprefix("megabasterd2_"): p for p in (ui / "i18n").glob("megabasterd2_*.ts")}
assert paths.keys() == codes - {"en"}, "Unexpected set of desktop catalogs"
cmake = (ui / "CMakeLists.txt").read_text(encoding="utf-8")
# Keep the interface and documentation free of middle dots.
for folder in (ui.parent, ui.parents[1] / "docs"):
    for file in folder.rglob("*"):
        if file.suffix in {".qml", ".ts", ".cpp", ".hpp", ".mm", ".md", ".html", ".js"}:
            assert not {chr(183), chr(8226)}.intersection(file.read_text(encoding="utf-8")), file
assert chr(183) not in (ui.parents[1] / "README.md").read_text(encoding="utf-8")
parser = argparse.ArgumentParser()
parser.add_argument("--lupdate", default=shutil.which("lupdate"), help="Qt 6 lupdate executable")
options = parser.parse_args()
before = {path: path.read_bytes() for path in paths.values()}
reference = None
if options.lupdate:
    # Never update tracked TS files in place. In particular, do not let lupdate
    # infer translations for a new key from a similar but unrelated old one.
    with tempfile.TemporaryDirectory() as temp:
        extracted = Path(temp) / "source.ts"
        # Test fixtures quote production keys too. They cannot keep a deleted message alive.
        sources = Path(temp) / "sources.lst"
        sources.write_text("\n".join(p.relative_to(ui).as_posix() for p in sorted(ui.rglob("*"))
                                      if p.suffix in {".qml", ".cpp", ".mm", ".hpp", ".js", ".h"}
                                      and p.name != "desktop_smoke.cpp"), encoding="utf-8")
        subprocess.run([options.lupdate, "@" + str(sources), "-locations",
                        "none", "-no-obsolete", "-silent", "-ts", str(extracted)], check=True, cwd=ui)
        reference = {(c.findtext("name"), m.findtext("source"))
                     for c in ET.parse(extracted).iter("context") for m in c.iter("message")}
        assert reference, "No translatable messages found"
else:
    print("Qt lupdate unavailable. Checking catalog parity only. CI requires Qt source extraction.")
assert success.keys() == paths.keys()
for code, path in paths.items():
    assert "i18n/" + path.name in cmake
    assert before[path] == path.read_bytes(), ("Extraction changed a reviewed file", path)
    catalog = ET.fromstring(before[path].decode("utf-8"))
    assert catalog.get("language") == code and catalog.get("sourcelanguage") == "en"
    translations = {}
    for context in catalog.findall("context"):
        for message in context.findall("message"):
            text = message.findtext("source")
            key = (context.findtext("name"), text)
            target = message.find("translation")
            assert key[0] and text and text.strip() and not message.get("type"), (code, key)
            assert key not in translations, (code, key)
            assert target is not None and not target.get("type") and (target.text or "").strip(), (code, key)
            assert sorted(reserved.findall(text)) == sorted(reserved.findall(target.text)), (code, key, target.text)
            assert not re.search(r"\ufffd|⁇|<unk>", target.text), (code, key)
            assert text.count("\n") == target.text.count("\n"), (code, key, "line breaks")
            assert re.findall(r"\d+–\d+", text) == re.findall(r"\d+–\d+", target.text), (code, key, "ranges")
            if text == "Record diagnostic events for troubleshooting. The live view keeps the latest %1 lines.":
                assert "%1" in target.text, (code, key)
            if text == "The previous destination is unknown. Use the current download folder?":
                assert target.text.endswith(("?", "？", ";", ";")), (code, key)
            translations[key] = target.text
    if reference is None:
        reference = set(translations)
    assert reference == translations.keys(), (code, reference.symmetric_difference(translations.keys()))
    review_catalog(code, translations)
for candidate in candidates:
    print("Review candidate:", candidate)
main = (ui / "Main.qml").read_text(encoding="utf-8")
assert "netText(" not in main
for source in re.findall(r'qsTr\("([^"\\\\]+)"', main):
    assert ("Main", source) in reference, source
for key in (("Main", "Cannot load the translation file."), ("ProxyPage", "Test SmartProxy list"), ("ProxyPage", "Parallel tests (1–100)"),
            ("QObject", "Cannot load proxy credentials. Unlock the system credential store and retry.")):
    assert key in reference, key
print(f"{len(codes)} languages, {len(reference)} messages per translation, all placeholders preserved")
