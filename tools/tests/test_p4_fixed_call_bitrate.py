"""Verify 43C video encoder contract lives in 3.0 shared HAL camera driver."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class FixedCallBitrate(unittest.TestCase):
    def test_43c_h264_capability_uses_shared_hal_encoder(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertIn("camera-h264", board["capabilities"])
        self.assertEqual(board["tier"], "T3")
        encoder = (ROOT / "hal/drivers/camera/esp-idf/h264_hw.c").read_text(encoding="utf-8")
        self.assertIn("esp_h264_enc_single_hw.h", encoder)


if __name__ == "__main__":
    unittest.main()
