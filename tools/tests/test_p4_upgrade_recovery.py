"""Replay factory boots against an interrupted C6 update via app_main."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
SOURCE = TOOLS.parent / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/factory/upgrade.c"


class FactoryRecovery(unittest.TestCase):
    def test_reboot_sequence(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in re.findall(r'^#include "([^"]+)"', SOURCE.read_text(), re.M):
                header = root / name
                header.parent.mkdir(exist_ok=True)
                header.touch()
            harness = TOOLS / "tests/p4_upgrade_replay.c"
            output = root / "replay"
            subprocess.run(["cc", "-I", str(root), "-I", str(SOURCE.parent),
                            str(harness), "-o", str(output)], check=True)
            subprocess.run([str(output)], check=True)


if __name__ == "__main__":
    unittest.main()
