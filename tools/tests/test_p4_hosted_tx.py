"""Verify 43C uses the 3.0 shared Hosted coprocessor HAL driver."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class HostedTx(unittest.TestCase):
    def test_43c_network_uses_hosted_coprocessor_driver(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertIn("wifi-hosted", board["capabilities"])
        self.assertEqual(board["wiring"]["devices"]["network"]["driver"], "hosted")
        self.assertEqual(board["wiring"]["buses"]["sdio"]["slave_version"], "2.13.1")
        self.assertTrue((ROOT / "hal/drivers/hosted/include/xiaotai/drivers/coprocessor_hosted.h").is_file())


if __name__ == "__main__":
    unittest.main()
