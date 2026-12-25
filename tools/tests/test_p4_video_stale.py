"""Verify 43C multi-key button wiring and explicit keys contract on 3.0 shared firmware."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class StaleVideo(unittest.TestCase):
    def test_43c_multikey_buttons_avoid_strapping_gpios(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        readable = [k for k in board["keys"] if k["software_readable"]]
        buttons = board["wiring"]["devices"]["buttons"]
        self.assertEqual(len(readable), len(buttons))
        self.assertEqual([b["pin"] for b in buttons], [23, 21, 28])
        for btn in buttons:
            self.assertNotIn(btn["pin"], {34, 35, 36, 37, 38})


if __name__ == "__main__":
    unittest.main()
