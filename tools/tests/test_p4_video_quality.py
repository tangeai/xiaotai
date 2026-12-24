"""Verify 43C 32 MiB flash/PSRAM resources and DSI LDO power contract."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VideoQuality(unittest.TestCase):
    def test_43c_memory_and_dsi_ldo_power_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertEqual(board["resources"]["flash_bytes"], 33554432)
        self.assertEqual(board["resources"]["psram_bytes"], 33554432)
        dsi = board["wiring"]["buses"]["dsi"]
        self.assertEqual((dsi["lanes"], dsi["lane_mbps"], dsi["ldo_channel"], dsi["ldo_mv"]),
                         (2, 500, 3, 2500))


if __name__ == "__main__":
    unittest.main()
