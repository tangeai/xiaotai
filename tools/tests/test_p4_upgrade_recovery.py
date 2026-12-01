"""Replay factory boots against an interrupted C6 update via app_main."""
import csv
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1]
SOURCE = TOOLS.parent / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/factory/upgrade.c"


class FactoryRecovery(unittest.TestCase):
    def test_factory_and_legacy_ota_partitions(self):
        board = SOURCE.parent.parent
        for table, offsets in [(board / 'partitions.csv', [0x10000, 0x740000]),
                               (SOURCE.parent / 'partitions.csv', [0x200000, 0x930000])]:
            with self.subTest(table=table):
                rows = list(csv.reader(line for line in table.read_text().splitlines()
                                       if line.strip() and not line.startswith('#')))
                regions = {row[0].strip(): (row[2].strip(), int(row[3], 0), int(row[4], 0))
                           for row in rows}
                for index, offset in enumerate(offsets):
                    slot = f'ota_{index}'
                    self.assertEqual(regions[slot], (slot, offset, 0x730000))
                if table.parent == SOURCE.parent:
                    self.assertEqual(regions['factory'], ('factory', 0x10000, 0x1f0000))
                    self.assertLessEqual((SOURCE.parent / 'c6-updater.img').stat().st_size,
                                         regions['factory'][2])
                    self.assertEqual(regions['coredump'][1:], (0x1060000, 0x10000))
                    self.assertEqual(regions['storage'][1:], (0x1070000, 0x180000))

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
