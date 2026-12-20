"""Reject incomplete CTest reports before packaging any desktop build."""

from pathlib import Path
import sys
import xml.etree.ElementTree as ET


REQUIRED = {
    "core.slot_budget", "smartproxy.sdk_bridge", "megacrypter.protocol",
    "desktop.smoke", "desktop.i18n.es", "desktop.catalogs", "desktop.streaming",
    "desktop.download.waits", "desktop.profile_backup", "desktop.legacy_file",
    "desktop.proxy_list", "desktop.general_proxy",
}
NATIVE = {"platform.credentials.native", "desktop.automation", "desktop.queue.native"}


def verify(report, native):
    required = REQUIRED | NATIVE if native else REQUIRED
    cases = list(ET.parse(report).iter("testcase"))
    missing = required.difference(case.get("name") for case in cases)
    incomplete = [case.get("name", "?") for case in cases
                  if case.get("status") != "run" or any(case.find(tag) is not None
                                                       for tag in ("failure", "error", "skipped"))]
    if missing or incomplete:
        raise SystemExit(f"Missing tests {sorted(missing)}, incomplete tests {incomplete}. See {report}")
    print(f"Verified {len(cases)} passing tests in {report}")


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[2] not in ("ON", "OFF"):
        raise SystemExit("Expected tests.xml and native vault mode ON or OFF")
    verify(Path(sys.argv[1]), sys.argv[2] == "ON")
