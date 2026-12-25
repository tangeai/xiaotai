"""Check the board identity emitted by the BK7258 v2 board manifest and probe archive."""
from pathlib import Path
import json
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class ProbeIdentity(unittest.TestCase):
    def test_v2_manifest_and_probe_evidence_match_lckfb_bk7258(self):
        board_path = ROOT / "boards/lckfb/bk7258/board.json"
        product_path = ROOT / "products/companion/product.json"
        board = json.loads(board_path.read_text(encoding="utf-8"))
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["id"], "lckfb-bk7258")
        self.assertEqual(board["project_dir"], "firmware/beken/app")
        probe_path = ROOT / board["evidence"]["probe_report"]
        self.assertEqual(
            board["evidence"]["probe_report"],
            "docs/boards/lckfb-bk7258/probe-report.hardware.json",
        )
        probe = json.loads(probe_path.read_text(encoding="utf-8"))
        self.assertEqual(probe["identity"]["soc"], "BK7258")

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            self.assertEqual(gen.run(ROOT, board_path, product_path, out, False), [])
            code = (out / "xiaotai_board_gen.c").read_text(encoding="ascii")
            header = (out / gen.HEADER_NAME).read_text(encoding="ascii")
            self.assertIn('.model = "lckfb-bk7258"', code)
            self.assertIn('.profile_chip = "BK7258"', code)
            self.assertRegex(header, r'XIAOTAI_MIGRATION_VERSION\s+"2\.1\.6"')
            self.assertRegex(header, r'XIAOTAI_MIGRATION_BUILD\s+127u')

    def test_v2_manifest_and_hardware_ir_match_mgkfb_bk7258(self):
        board_path = ROOT / "boards/mgkfb/bk7258/board.json"
        product_path = ROOT / "products/companion/product.json"
        board = json.loads(board_path.read_text(encoding="utf-8"))
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["id"], "mgkfb-bk7258")
        self.assertEqual(board["project_dir"], "firmware/beken/app")
        ir_path = ROOT / board["evidence"]["hardware_ir"]
        self.assertEqual(
            board["evidence"]["hardware_ir"],
            "docs/boards/mgkfb-bk7258/hardware-ir.json",
        )
        ir = json.loads(ir_path.read_text(encoding="utf-8"))
        self.assertEqual(ir["board"]["soc"]["value"], "BK7258")

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            self.assertEqual(gen.run(ROOT, board_path, product_path, out, False), [])
            code = (out / "xiaotai_board_gen.c").read_text(encoding="ascii")
            header = (out / gen.HEADER_NAME).read_text(encoding="ascii")
            self.assertIn('.model = "mgkfb-bk7258"', code)
            self.assertIn('.profile_chip = "BK7258"', code)
            self.assertRegex(header, r'XIAOTAI_MIGRATION_VERSION\s+"2\.1\.6"')
            self.assertRegex(header, r'XIAOTAI_MIGRATION_BUILD\s+71u')
            self.assertRegex(header, r'XIAOTAI_BOARD_PSRAM_BYTES\s+16777216\b')
            self.assertRegex(header, r'XIAOTAI_BOARD_DISPLAY_COUNT\s+2\b')
            self.assertRegex(header, r'XIAOTAI_BOARD_KEY_COUNT\s+4\b')


if __name__ == "__main__":
    unittest.main()
