"""Verify P4 factory-dual-ota / legacy-dual-ota partition tables and flash redirect guards."""
import csv
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware import product_build  # noqa: E402


class FactoryRecovery(unittest.TestCase):
    def test_factory_and_legacy_ota_partitions(self):
        for layout, offsets in (
            ("legacy-dual-ota", [0x10000, 0x740000]),
            ("factory-dual-ota", [0x200000, 0x930000]),
        ):
            with self.subTest(layout=layout):
                rows = list(csv.reader(
                    line for line in product_build.P4_PARTITIONS[layout].splitlines()
                    if line.strip() and not line.startswith("#")
                ))
                regions = {row[0].strip(): (row[2].strip(), int(row[3], 0), int(row[4], 0))
                           for row in rows}
                for index, offset in enumerate(offsets):
                    slot = f"ota_{index}"
                    self.assertEqual(regions[slot], (slot, offset, 0x730000))
                if layout == "factory-dual-ota":
                    self.assertEqual(regions["factory"], ("factory", 0x10000, 0x1F0000))
                    self.assertEqual(regions["coredump"][1:], (0x1060000, 0x10000))
                    self.assertEqual(regions["storage"][1:], (0x1070000, 0x180000))

    def test_flash_factory_cmake_protects_factory_slot_and_rejects_flash_encryption(self):
        cmake = (ROOT / "firmware/esp-idf/app/flash_factory.cmake").read_text(encoding="utf-8")
        for token in (
            "CONFIG_SECURE_FLASH_ENC_ENABLED",
            "CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE",
            "0x200000",
            "0x10000",
            "esptool_py_flash_target_image",
            "esptool_py_flash_to_partition",
        ):
            self.assertIn(token, cmake)


if __name__ == "__main__":
    unittest.main()
