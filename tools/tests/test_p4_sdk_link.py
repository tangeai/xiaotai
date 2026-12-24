"""Verify 43C P4 silicon revision (<v3, 360 MHz) and TiRTC SDK manifest remain aligned."""
import json
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class P4SdkLinkTest(unittest.TestCase):
    def test_43c_p4_revision_min_and_tirtc_package_contract(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board_path = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product_path = ROOT / "products/companion/product.json"
        board = json.loads(board_path.read_text(encoding="utf-8"))
        self.assertEqual(board["wiring"]["p4"]["revision_min"], 100)
        self.assertEqual(board["wiring"]["p4"]["cpu_mhz"], 360)
        files = gen.render(ROOT, board_path, product_path)
        p4_defaults = files["xiaotai_p4.defaults"].decode("ascii")
        self.assertIn("CONFIG_ESP32P4_SELECTS_REV_LESS_V3=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP32P4_REV_MIN_100=y\n", p4_defaults)
        self.assertIn("CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ_360=y\n", p4_defaults)
        self.assertTrue(
            (ROOT / "platforms/esp-idf/third_party/tirtc/esp32p4/rev-lt3-idf6.1.1/SHA256SUMS.txt").is_file()
        )


if __name__ == "__main__":
    unittest.main()
