"""Validate the application messages without Qt, network access or user settings."""
from pathlib import Path
import re
import xml.etree.ElementTree as ET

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
reference = None
for code, path in paths.items():
    assert "i18n/" + path.name in cmake
    catalog = ET.parse(path).getroot()
    assert catalog.get("language") == code and catalog.get("sourcelanguage") == "en"
    translations = {}
    for context in catalog.findall("context"):
        for message in context.findall("message"):
            text = message.findtext("source")
            key = (context.findtext("name"), text)
            target = message.find("translation")
            assert key not in translations, (code, key)
            assert target is not None and not target.get("type") and (target.text or "").strip(), (code, key)
            assert sorted(reserved.findall(text)) == sorted(reserved.findall(target.text)), (code, key, target.text)
            assert not re.search(r"\ufffd|⁇|<unk>|78[12]\d", target.text), (code, key)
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
    for context, first, second in (
        ("QueueView", "Downloads", "Uploads"),
        ("AccountList", "Signed in", "Signed out"),
        ("QueueView", "Clear cancelled", "Clear failed"),
    ):
        assert translations[context, first] != translations[context, second], (code, context, first, second)
main = (ui / "Main.qml").read_text(encoding="utf-8")
assert "netText(" not in main
for source in re.findall(r'qsTr\("([^"\\\\]+)"', main):
    assert ("Main", source) in reference, source
for key in (("Main", "Cannot load the translation file."), ("ProxyPage", "Test SmartProxy list"), ("ProxyPage", "Parallel tests (1–100)"),
            ("QObject", "Cannot load proxy credentials. Unlock the system credential store and retry.")):
    assert key in reference, key
print(f"{len(codes)} languages, {len(reference)} messages per translation, all placeholders preserved")
