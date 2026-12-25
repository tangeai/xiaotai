"""BK SDK diagnostic patches keep routine traces at DEBUG level."""

import unittest

from test_s3_product_regressions import ROOT


class BKButtonLogLevels(unittest.TestCase):
    def test_speaker_close_trace_is_debug(self):
        patch = (ROOT / 'platforms/beken/tools/patches/bk-avdk-speaker-close-diagnostics.patch').read_text()
        self.assertNotIn('+    LOGI("[DEBUG-bk-spk-close]', patch)
        self.assertIn('+    LOGD("[DEBUG-bk-spk-close]', patch)


if __name__ == '__main__':
    unittest.main()
