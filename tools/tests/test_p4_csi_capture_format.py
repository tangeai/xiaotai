"""Verify 3.0 CSI camera driver and 43C OV5647 sensor wiring contract."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class CsiCaptureFormat(unittest.TestCase):
    def test_43c_csi_driver_and_ov5647_sensor_identity(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        cam = board["wiring"]["devices"]["camera"]
        self.assertEqual(cam["driver"], "csi")
        self.assertEqual((cam["sensor_address"], cam["sensor_id_reg"], cam["sensor_id"]),
                         (0x36, 0x300A, 0x5647))
        driver = (ROOT / "hal/drivers/camera/esp-idf/camera_csi.c").read_text(encoding="utf-8")
        self.assertIn("xiaotai_camera_csi_create", driver)


if __name__ == "__main__":
    unittest.main()
