# SPDX-License-Identifier: MIT
"""Check the subscription layout selected by staged no-PSRAM projects."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import build_3_0 as build
from firmware.product_build import NO_EXTERNAL_RAM


class CompactSubscriptionTests(unittest.TestCase):
    def test_staged_profiles_keep_subscriber_capacity(self):
        root = build.IDF.parents[1]
        boards = ("xmini/c3-v3", "waveshare/esp32-c6-touch-amoled-1-8-v2", "lckfb/szpi-esp32s3")
        for board in boards:
            with self.subTest(board=board), tempfile.TemporaryDirectory() as tmp:
                target, project = build.stage(root / "boards" / board / "board.json",
                                              root / "products/companion/product.json", Path(tmp), None)
                config = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
                self.assertEqual("CONFIG_XIAOTAI_FRAMEWORK_COMPACT_SUBSCRIBERS=y" in config,
                                 target in NO_EXTERNAL_RAM)
                self.assertFalse(any(line.startswith("CONFIG_XIAOTAI_FRAMEWORK_MAX_SUBSCRIBERS=")
                                     for line in config))


if __name__ == "__main__":
    unittest.main()
