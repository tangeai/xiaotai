"""Verify 3.0 shared media playback and 43C v2 audio manifest replace legacy starter_media."""
import json
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[2]


class P4AIPlayback(unittest.TestCase):
    def test_43c_uses_shared_3_0_media_pipeline(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = json.loads((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text())
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["project_dir"], "firmware/esp-idf/app")
        pipeline = (ROOT / "core/media/src/pipeline.c").read_text()
        audio = (ROOT / "core/media/src/audio.c").read_text()
        self.assertIn("XIAOTAI_FRAME_AGAIN", pipeline)
        self.assertIn("XIAOTAI_PLAYBACK_BURST", audio)
        self.assertIn("XIAOTAI_PLAYBACK_CONTINUOUS", audio)


if __name__ == "__main__":
    unittest.main()
