"""Verify 43C audio I2S/ES7210/ES8311 configuration on the 3.0 shared firmware."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4AudioScheduling(unittest.TestCase):
    def test_43c_i2s_dma_and_codec_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        i2s = board["wiring"]["buses"]["i2s"]
        self.assertEqual((i2s["i2s_port"], i2s["mclk_multiple"]), (1, 256))
        self.assertGreaterEqual(i2s["dma_descriptors"], 6)
        self.assertEqual(i2s["dma_frames"], 240)
        self.assertEqual(board["peripherals"]["microphone"]["sample_rate_hz"], 16000)
        self.assertEqual(board["peripherals"]["speaker"]["sample_rate_hz"], 16000)


if __name__ == "__main__":
    unittest.main()
