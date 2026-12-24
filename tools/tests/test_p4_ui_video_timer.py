"""Verify 43C display uses 3.0 ST7701 MIPI-DSI driver and GT911 polling touch driver."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4UiVideoTimer(unittest.TestCase):
    def test_43c_st7701_dsi_and_gt911_polling_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        disp = board["wiring"]["devices"]["display"]
        touch = board["wiring"]["devices"]["touch"]
        self.assertEqual((disp["driver"], disp["rotation"], disp["buffers"]), ("st7701", 90, 2))
        self.assertEqual((touch["driver"], touch["address"], touch["alternate_address"], touch["polling"]),
                         ("gt911", 0x5D, 0x14, True))


if __name__ == "__main__":
    unittest.main()
