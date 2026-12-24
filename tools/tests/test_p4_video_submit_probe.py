"""Verify 43C ST7701 display timings and inverted PWM backlight contract."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VideoSubmitProbe(unittest.TestCase):
    def test_43c_st7701_timings_and_backlight_polarity(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        disp = board["wiring"]["devices"]["display"]
        self.assertEqual((disp["pixel_clock_hz"], disp["hbp"], disp["hsync"], disp["hfp"]),
                         (30000000, 42, 12, 42))
        self.assertEqual((disp["vbp"], disp["vsync"], disp["vfp"]), (2, 8, 60))
        self.assertEqual((disp["reset_pin"], disp["backlight_pin"], disp["backlight_hz"]),
                         (27, 26, 5000))
        self.assertTrue(disp["backlight_active_low"])


if __name__ == "__main__":
    unittest.main()
