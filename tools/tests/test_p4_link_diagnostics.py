"""Verify 43C Hosted SDIO slave version propagates into generated header and CMake."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class LinkDiagnostics(unittest.TestCase):
    def test_43c_hosted_slave_version_is_generated(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        files = gen.render(ROOT, board, product)
        self.assertIn('XIAOTAI_HOSTED_SLAVE_VERSION', files[gen.HEADER_NAME].decode("ascii"))
        self.assertIn('set(XIAOTAI_HOSTED_SLAVE_VERSION "2.13.1")', files[gen.CMAKE_NAME].decode("ascii"))


if __name__ == "__main__":
    unittest.main()
