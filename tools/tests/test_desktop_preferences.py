import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DesktopPreferencesTest(unittest.TestCase):
    def test_preferences_persistence_validation_and_reset_gate(self):
        with tempfile.TemporaryDirectory() as work:
            program = Path(work) / "desktop_prefs"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Itools/tests/fixtures/desktop", "-Iplatforms/desktop/include",
                "tools/tests/test_desktop_preferences.c",
                "platforms/desktop/src/desktop_preferences.c",
                "-o", str(program),
            ], cwd=ROOT, check=True)
            subprocess.run([str(program)], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
