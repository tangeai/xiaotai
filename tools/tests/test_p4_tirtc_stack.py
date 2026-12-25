"""Verify P4 shared app keeps TiRTC integration isolated inside net/rtc/tirtc."""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4TiRtcStackTest(unittest.TestCase):
    def test_tirtc_backend_is_isolated_and_legacy_43c_removed(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        app_cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("xiaotai_rtc_tirtc", app_cmake)
        self.assertTrue((ROOT / "net/rtc/tirtc").is_dir())


if __name__ == "__main__":
    unittest.main()
