"""Verify P4 recognition runtime admission in starter_runtime and 43C ES7210 TDM4 wiring."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4RecognitionTest(unittest.TestCase):
    def test_runtime_is_enabled_for_p4(self):
        source = (ROOT / "platforms/esp-idf/components/starter_runtime/src/starter_runtime.c").read_text()
        self.assertIn("#elif CONFIG_IDF_TARGET_ESP32P4\n    starter_recognition_init();", source)
        p4_profile = source.split("#if CONFIG_IDF_TARGET_ESP32P4\n    static const char profile[] =")[1].split("#else")[0]
        self.assertIn("XIAOTAI_PROFILE_VERSION", p4_profile)

    def test_43c_es7210_primary_and_reference_slots(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        adc = board["wiring"]["devices"]["adc"]
        self.assertEqual(adc["driver"], "es7210")
        self.assertEqual(adc["tdm_slots"], 4)
        self.assertEqual(adc["mic_slot"], 2)
        self.assertEqual(adc["reference_slot"], 1)


if __name__ == "__main__":
    unittest.main()
