"""Regression cases for the desktop packaging gate. Uses only Python's standard library."""
from pathlib import Path
import runpy
import tempfile
import unittest
import xml.etree.ElementTree as ET
from contextlib import redirect_stdout
from io import StringIO

gate = runpy.run_path(str(Path(__file__).resolve().parents[1] / "scripts/verify_desktop_tests.py"))


class DesktopReportTests(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.report = Path(folder.name) / "tests.xml"
        self.root = ET.Element("testsuite")
        for name in sorted(gate["REQUIRED"]):
            ET.SubElement(self.root, "testcase", name=name, status="run")

    def verify(self, native=False, platform="linux"):
        ET.ElementTree(self.root).write(self.report)
        with redirect_stdout(StringIO()):
            gate["verify"](self.report, native, platform)

    def test_platforms(self):
        self.verify()
        self.verify(platform="darwin")
        with self.assertRaises(SystemExit):
            self.verify(True)
        for name in gate["NATIVE"]:
            ET.SubElement(self.root, "testcase", name=name, status="run")
        self.verify(True)
        with self.assertRaisesRegex(SystemExit, "platform.profile.windows"):
            self.verify(True, "win32")
        ET.SubElement(self.root, "testcase", name="platform.profile.windows", status="run")
        self.verify(True, "win32")

    def test_missing_and_duplicate(self):
        self.root[0].set("name", self.root[1].get("name"))
        with self.assertRaisesRegex(SystemExit, "duplicate"):
            self.verify()

    def test_unexpected_incomplete_case(self):
        extra = ET.SubElement(self.root, "testcase", name="extra", status="notrun")
        with self.assertRaises(SystemExit):
            self.verify()
        extra.set("status", "run")
        for tag in ("failure", "error", "skipped"):
            child = ET.SubElement(extra, tag)
            with self.assertRaises(SystemExit):
                self.verify()
            extra.remove(child)
        self.verify()

    def test_invalid_totals(self):
        for key in ("tests", "skipped", "errors", "disabled", "failures"):
            self.root.set(key, "1")
            with self.assertRaisesRegex(SystemExit, key):
                self.verify()
            del self.root.attrib[key]


if __name__ == "__main__":
    unittest.main()
