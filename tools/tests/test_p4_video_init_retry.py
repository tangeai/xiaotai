"""Verify 43C uses 3.0 HAL camera and ST7701 display factories without legacy p4_hardware."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class VideoInitRetry(unittest.TestCase):
    def test_43c_shared_hal_drivers_replace_legacy_p4_hardware(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        self.assertTrue((ROOT / "hal/drivers/st7701/st7701.c").is_file())
        self.assertTrue((ROOT / "hal/drivers/gt911/gt911.c").is_file())
        self.assertTrue((ROOT / "hal/drivers/camera/esp-idf/camera_csi.c").is_file())


if __name__ == "__main__":
    unittest.main()
