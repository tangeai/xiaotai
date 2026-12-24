"""Verify 43C camera and display wiring contract after migration to firmware/esp-idf/app."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class CallMjpeg(unittest.TestCase):
    def test_43c_declares_ov5647_csi_and_800x480_st7701(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        disp = board["peripherals"]["display"]
        cam = board["peripherals"]["camera"]
        self.assertEqual((disp["part"], disp["width"], disp["height"]), ("ST7701", 800, 480))
        self.assertEqual((cam["part"], cam["codec"], cam["width"], cam["height"]),
                         ("OV5647", "h264", 1280, 960))
        self.assertEqual(board["wiring"]["devices"]["camera"]["driver"], "csi")


if __name__ == "__main__":
    unittest.main()
