"""Verify CALL-only MJPEG vs VoIP H.264 codec isolation in starter_runtime and 43C v2 manifest."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class CallMjpeg(unittest.TestCase):
    def test_runtime_profile_isolates_call_mjpeg_and_voip_h264(self):
        runtime = (ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c").read_text()
        call = runtime[runtime.index('"\\"call\\":'):runtime.index('"\\"voip\\":')]
        voip = runtime[runtime.index('"\\"voip\\":'):runtime.index("#else", runtime.index('"\\"voip\\":'))]
        self.assertIn('up_video_mt\\":[\\"mjpeg', call)
        self.assertIn('down_video_mt\\":[\\"mjpeg', call)
        self.assertIn('up_video_mt\\":\\"h264', voip)
        self.assertIn('down_video_mt\\":\\"mjpeg', voip)

    def test_43c_declares_ov5647_csi_and_800x480_st7701(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        disp = board["peripherals"]["display"]
        cam = board["peripherals"]["camera"]
        self.assertEqual((disp["part"], disp["width"], disp["height"]), ("ST7701", 800, 480))
        self.assertEqual((cam["part"], cam["codec"], cam["width"], cam["height"]),
                         ("OV5647", "h264", 1280, 960))
        self.assertEqual(board["wiring"]["devices"]["camera"]["driver"], "csi")


if __name__ == "__main__":
    unittest.main()
