import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


class DesktopDevicesTest(unittest.TestCase):
    def test_device_lifecycle_through_platform_adapter(self):
        with tempfile.TemporaryDirectory() as work:
            program = Path(work) / "devices"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-D__APPLE__", "-Itools/tests/fixtures/desktop", "-Iplatforms/desktop/include", "-Iproduct/include", "product/src/xiaotai_log.c",
                "tools/tests/test_desktop_devices.c", "platforms/desktop/src/desktop_devices.c",
                "-lm", "-o", str(program),
            ], cwd=ROOT, check=True)
            subprocess.run([str(program)], cwd=work, check=True)


if __name__ == "__main__":
    unittest.main()
