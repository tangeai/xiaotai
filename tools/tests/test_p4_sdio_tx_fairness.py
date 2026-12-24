"""Verify 43C Hosted SDIO 4-bit bus pins and link timeout contract on 3.0 shared firmware."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class SdioTxFairness(unittest.TestCase):
    def test_43c_sdio_4bit_bus_and_hosted_timeout_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        sdio = board["wiring"]["buses"]["sdio"]
        self.assertEqual((sdio["clk_pin"], sdio["cmd_pin"]), (18, 19))
        self.assertEqual(sdio["data_pins"], [14, 15, 16, 17])
        self.assertEqual((sdio["reset_pin"], sdio["reset_active_level"]), (54, "high"))
        self.assertEqual(board["wiring"]["devices"]["network"]["link_timeout_ms"], 10000)


if __name__ == "__main__":
    unittest.main()
