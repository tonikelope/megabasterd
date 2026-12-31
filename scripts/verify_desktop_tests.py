"""Reject incomplete CTest reports before packaging any desktop build."""

from pathlib import Path
from collections import Counter
import sys
import xml.etree.ElementTree as ET


REQUIRED = {
    "core.cancellation.native", "core.cancellation.portable", "core.recovery_permissions",
    "sdk.download_ranges", "sdk.public_folder", "sdk.smoke", "sdk.account",
    "persistence.history", "platform.credentials", "smartproxy.policy",
    "smartproxy.import", "smartproxy.credentials", "desktop.release", "desktop.dlc",
    "desktop.split.stress", "desktop.tray",
    "core.slot_budget", "smartproxy.sdk_bridge", "megacrypter.protocol",
    "desktop.smoke", "desktop.i18n.es", "desktop.catalogs", "desktop.translation_profile", "desktop.streaming",
    "desktop.download.waits", "desktop.profile_backup", "desktop.legacy_file",
    "desktop.proxy_list", "desktop.general_proxy",
}
NATIVE = {"platform.credentials.native", "desktop.automation", "desktop.queue.native"}


def verify(report, native, platform=sys.platform):
    required = REQUIRED.copy()
    if native:
        required.update(NATIVE)
        if platform == "win32":
            required.add("platform.profile.windows")
    suite = ET.parse(report).getroot()
    cases = list(suite.iter("testcase"))
    names = Counter(case.get("name", "") for case in cases)
    missing = required.difference(names)
    duplicates = [name for name, count in names.items() if count > 1]
    incomplete = [case.get("name", "?") for case in cases
                  if not case.get("name") or case.get("status") != "run"
                  or any(case.find(tag) is not None for tag in ("failure", "error", "skipped"))]
    counts = {"tests": len(cases), "failures": 0, "errors": 0, "skipped": 0, "disabled": 0}
    invalid = [key for key, value in counts.items() if suite.get(key, str(value)) != str(value)]
    if missing or incomplete or duplicates or invalid:
        raise SystemExit(f"Missing {sorted(missing)}, incomplete {incomplete}, duplicate {duplicates}, "
                         f"inconsistent counts {invalid}. See {report}")
    print(f"Verified {len(cases)} passing tests in {report}")


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[2] not in ("ON", "OFF"):
        raise SystemExit("Expected tests.xml and native vault mode ON or OFF")
    verify(Path(sys.argv[1]), sys.argv[2] == "ON")
