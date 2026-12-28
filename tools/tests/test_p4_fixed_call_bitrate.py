"""Verify 43C video encoder contract lives in 3.0 shared HAL and port codec."""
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
        adapter = (ROOT / "hal/adapters/h264_encoder.c").read_text(encoding="utf-8")
        self.assertIn("xiaotai_chip_query(XIAOTAI_CHIP_CODEC)", adapter)
        self.assertIn("ops->open_h264(", adapter)
        self.assertIn("ops->submit_h264(", adapter)
        self.assertNotIn("esp_h264", adapter)
        self.assertIn("adapters/h264_encoder.c", (ROOT / "hal/CMakeLists.txt").read_text())
        self.assertNotIn("esp_h264", (ROOT / "hal/drivers/camera/CMakeLists.txt").read_text())
        port = (ROOT / "port/CMakeLists.txt").read_text()
        self.assertIn("esp-idf/codec_h264.c", port)
        self.assertIn("xiaotai_attach_h264(", port)
        self.assertIn("esp-idf/h264_native.c", port)
        native = (ROOT / "port/esp-idf/h264_native.c").read_text(encoding="utf-8")
        self.assertIn("esp_h264_enc_hw_new(", native)
        self.assertIn(".bitrate = a->bitrate_bps", native)


if __name__ == "__main__":
    unittest.main()
