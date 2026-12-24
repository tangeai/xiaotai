"""Check that the P4 4.3C schema v2 config enables cache-safe DSI ISR and OTA rollback."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class P4OtaDisplay(unittest.TestCase):
    def test_board_enables_cache_safe_display_and_rollback_defaults(self):
        board = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        files = gen.render(ROOT, board, product)
        defaults = files["xiaotai_p4.defaults"].decode("ascii").splitlines()
        self.assertIn("CONFIG_LCD_DSI_ISR_CACHE_SAFE=y", defaults)
        self.assertIn("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y", defaults)


if __name__ == "__main__":
    unittest.main()
