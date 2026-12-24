"""Verify 43C audio microphone/reference slots match ES7210 TDM4 schematic wiring."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4RecognitionTest(unittest.TestCase):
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
