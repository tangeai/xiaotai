"""Check the shared S3 board contract used by generated HAL driver tests."""
import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
BOARD = ROOT / "boards/lckfb/szpi-esp32s3/board.json"


class SzpiBoardAdapterTest(unittest.TestCase):
    def setUp(self):
        self.board = json.loads(BOARD.read_text(encoding="utf-8"))
        self.devices = self.board["wiring"]["devices"]

    def test_camera_uses_both_supported_sensors(self):
        camera = self.devices["camera"]
        self.assertEqual(camera["driver"], "dvp")
        self.assertEqual((camera["sensor_id"], camera["alternate_sensor_id"]), (0x2145, 0x9B))
        self.assertEqual(camera["power_pin"], dict(expander="pca9557", line=2, active_low=True))

    def test_full_duplex_audio_shares_one_clock(self):
        buses = self.board["wiring"]["buses"]
        self.assertEqual(buses["i2s"], dict(i2s_port=0, mclk_pin=38, bclk_pin=14, ws_pin=13,
                                            din_pin=12, dout_pin=45, mclk_multiple=256,
                                            dma_descriptors=6, dma_frames=240))
        self.assertIn("aec", self.board["capabilities"])
        for name, part in (("microphone", "ES7210"), ("speaker", "ES8311")):
            device = self.board["peripherals"][name]
            self.assertEqual((device["part"], device["sample_rate_hz"]), (part, 16000))
        self.assertEqual(self.devices["audio"]["amp_pin"], dict(expander="pca9557", line=1, active_low=False))

    def test_display_touch_and_boot_key(self):
        lcd = self.devices["display"]
        self.assertEqual((lcd["driver"], lcd["touch_address"]), ("st7789", 0x38))
        self.assertEqual((lcd["backlight_pin"], lcd["backlight_active_low"]), (42, True))
        self.assertEqual(lcd["cs_pin"], dict(expander="pca9557", line=0, active_low=True, external_pullup=True))
        key = self.devices["buttons"]
        self.assertEqual((key["pin"], key["active_low"], key["pullup"]), (0, True, True))


if __name__ == "__main__":
    unittest.main()
