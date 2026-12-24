"""Verify 43C v2 board manifest identity, hardware IR evidence, and generated I2C probe report."""
import json
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class Probe(unittest.TestCase):
    def test_v2_manifest_hardware_ir_and_generated_probe_match_43c(self):
        manifest = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        board = json.loads(manifest.read_text(encoding="utf-8"))
        self.assertEqual(board["schema_version"], 2)
        self.assertEqual(board["id"], "waveshare-esp32p4-touch-lcd-43c-v10")
        self.assertEqual(board["project_dir"], "firmware/esp-idf/app")
        ir_rel = board["evidence"]["hardware_ir"]
        self.assertEqual(ir_rel, "docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/hardware-ir.json")
        ir = json.loads((ROOT / ir_rel).read_text(encoding="utf-8"))
        self.assertEqual(ir["soc"]["target"], "esp32p4")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "generated"
            self.assertEqual(gen.run(ROOT, manifest, product, out, False), [])
            code = (out / "xiaotai_board_gen.c").read_text(encoding="ascii")
            self.assertIn('.model = "waveshare-esp32p4-touch-lcd-43c-v10"', code)
            self.assertIn('.profile_chip = "ESP32-P4"', code)
            self.assertIn("xiaotai_i2c_bus_probe(s_i2c, (uint8_t)a)", code)


if __name__ == "__main__":
    unittest.main()
