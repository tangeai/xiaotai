"""Check generated CoreS3 defaults, not the effective IDF config or boot.

Hardware oracle: CoreS3 schematic v1.0 page 3, U7 has only SIO0..SIO3.
"""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0  # noqa: E402

BOARD = ROOT / "boards/m5stack/cores3-lite/board.json"
PRODUCT = ROOT / "products/companion/product.json"


def config_values(path):
    return dict(line.split("=", 1) for line in path.read_text().splitlines()
                if line.startswith("CONFIG_") and "=" in line)


class CoreS3MemoryConfigTest(unittest.TestCase):
    def test_fresh_defaults_match_four_data_wire_psram(self):
        with tempfile.TemporaryDirectory() as directory:
            _, project = build_3_0.stage(BOARD, PRODUCT, Path(directory), None)
            values = config_values(project / "sdkconfig.defaults")
            defaults = (project / "sdkconfig.defaults").read_text()
        self.assertEqual(values.get("CONFIG_SPIRAM"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_MODE_QUAD"), "y",
                         "U7 is Quad PSRAM; Octal aborts before app_main")
        self.assertNotEqual(values.get("CONFIG_SPIRAM_MODE_OCT"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL"), "64")
        self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"), "131072")
        for option in ("ESP_WIFI_IRAM_OPT", "ESP_WIFI_RX_IRAM_OPT"):
            self.assertIn(f"# CONFIG_{option} is not set", defaults)

    def test_staging_refuses_retained_sdkconfig(self):
        with tempfile.TemporaryDirectory() as directory:
            out = Path(directory)
            project = out / "project"
            project.mkdir()
            retained = project / "sdkconfig"
            octal = "CONFIG_SPIRAM_MODE_OCT=y\n"
            retained.write_text(octal)
            with self.assertRaisesRegex(build_3_0.gen.ConfigError, "avoid stale sdkconfig"):
                build_3_0.stage(BOARD, PRODUCT, out, None)
            self.assertEqual(retained.read_text(), octal)


if __name__ == "__main__":
    unittest.main()
