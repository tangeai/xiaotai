# SPDX-License-Identifier: MIT
"""The shared chip profile must not replace a registered native application."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0 as build  # noqa: E402
from firmware import board_smoke  # noqa: E402

BOARD = ROOT / "boards/espressif/esp-mosaico-v3/board.json"
PRODUCT = ROOT / "products/companion/product.json"
PROFILE = build.IDF / "common/chips/esp32s31"


class S31ProfileTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def generate(self, manifest, name):
        out = self.work / name
        subprocess.run([sys.executable, str(ROOT / "tools/build_3_0.py"), "--generate-only",
                        "--board", str(manifest), "--product", str(PRODUCT), "--out", str(out),
                        "--tirtc-dir", ""], cwd=ROOT, capture_output=True, check=True)
        return out / "project"

    def test_registered_native_project_preserves_boot_and_layout(self):
        data = build.gen.read_json(BOARD)
        native = ROOT / data["project_dir"]
        project = self.generate(BOARD, "registered")
        for name in ("main/main.c", "main/boot_contract.c", "main/boot_contract.h", "dependencies.lock",
                     "partitions.csv", "sdkconfig.defaults", "sdkconfig.tirtc", "main/idf_component.yml",
                     "main/Kconfig.projbuild"):
            self.assertEqual((project / name).read_bytes(), (native / name).read_bytes(), name)
        self.assertFalse((project / "generated/xiaotai_board_gen.c").exists())

    def test_external_copy_does_not_inherit_native_boot(self):
        manifest = self.work / "board.json"
        manifest.write_bytes(BOARD.read_bytes())
        manifest.with_name("README.md").write_bytes(BOARD.with_name("README.md").read_bytes())
        out = self.work / "copy"
        with self.assertRaisesRegex(build.gen.ConfigError, "new boards require wiring"):
            build.stage(manifest, PRODUCT, out, None)
        self.assertFalse(out.exists())

    def test_external_wiring_consumes_shared_defaults_not_native_boot(self):
        board = board_smoke.new_board(ROOT)
        board.update(target="esp32s31", tier="T2")
        board["resources"].update(psram_bytes=16777216, ram_bytes=524288)
        manifest = self.work / "board.json"
        manifest.write_text(json.dumps(board), encoding="ascii")
        project = self.generate(manifest, "external")
        self.assertIn("CONFIG_MBEDTLS_HARDWARE_GCM=n",
                      (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines())
        self.assertTrue((project / "generated/xiaotai_board_gen.c").is_file())
        self.assertFalse((project / "main/boot_contract.c").exists())
        self.assertIn("xiaotai_home_start(", (project / "main/main.c").read_text(encoding="utf-8"))
        self.assertNotIn("main_app", (project / "partitions.csv").read_text(encoding="utf-8"))
        self.assertIn("CONFIG_FREERTOS_HZ=1000", (project / "sdkconfig.tirtc").read_text(encoding="utf-8"))
        self.assertIn("CONFIG_LIBC_PICOLIBC=y", (project / "sdkconfig.tirtc").read_text(encoding="utf-8"))
        native = ROOT / build.gen.read_json(BOARD)["project_dir"]
        for name in ("partitions.csv", "dependencies.lock", "sdkconfig.tirtc",
                     "main/idf_component.yml", "main/Kconfig.projbuild"):
            self.assertEqual((PROFILE / name).read_text(encoding="utf-8"),
                             (native / name).read_text(encoding="utf-8"), name)


if __name__ == "__main__":
    unittest.main()
