"""Verify 43C ESP-Hosted SDIO wiring and reset polarity in 3.0 generated defaults."""
from pathlib import Path
import sys
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class HostedRxTransfer(unittest.TestCase):
    def test_43c_hosted_sdio_pins_and_active_low_reset(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        files = gen.render(ROOT, board, product)
        hosted = files["xiaotai_hosted.defaults"].decode("ascii")
        for line in (
            "CONFIG_ESP_HOSTED_HOST_RESET_GPIO=54",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CLK=18",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_CMD=19",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D0=14",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D1=15",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D2=16",
            "CONFIG_ESP_HOSTED_HOST_SDIO_PIN_D3=17",
            "CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_LOW=y",
            "# CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH is not set",
        ):
            self.assertIn(line + "\n", hosted)
        self.assertNotIn("CONFIG_ESP_HOSTED_SDIO_RESET_ACTIVE_HIGH=y", hosted)


if __name__ == "__main__":
    unittest.main()
