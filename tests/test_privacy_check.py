import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

TOOL = Path(__file__).resolve().parent.parent / "tools" / "check_privacy.py"


def check(name, text):
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / name).write_text(text)
        return subprocess.run([sys.executable, str(TOOL), d], capture_output=True, text=True)


class PrivacyCheck(unittest.TestCase):
    def test_version_call_is_refused_outside_layout(self):
        r = check("web.c", "int v = kernel_get_fw_version();\n")
        self.assertEqual(r.returncode, 1, r.stderr)
        self.assertIn("web.c:1", r.stdout)

    def test_version_call_is_allowed_in_layout(self):
        self.assertEqual(check("layout.c", "return layout_for(kernel_get_fw_version());\n").returncode, 0)

    def test_logging_is_refused_in_layout(self):
        self.assertEqual(check("layout.c", 'LOG("fw %x", v);\n').returncode, 1)

    def test_identifiers_are_refused_everywhere(self):
        for word in ("sceNetGetMacAddress", "SIOCGIFHWADDR", "AF_LINK", "sceKernelGetOpenPsId",
                     "sceKernelGetProsperoSystemSwVersion", '"kern.sdk_version"', '"kern.version"',
                     '"hw.model"'):
            for name in ("layout.c", "main.c"):
                with self.subTest(word=word, file=name):
                    self.assertEqual(check(name, word + "\n").returncode, 1)

    def test_empty_folder_is_an_error(self):
        with tempfile.TemporaryDirectory() as d:
            r = subprocess.run([sys.executable, str(TOOL), d], capture_output=True)
        self.assertEqual(r.returncode, 2)


if __name__ == "__main__":
    unittest.main()
