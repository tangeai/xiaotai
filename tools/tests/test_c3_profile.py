# SPDX-License-Identifier: MIT
"""Stage the registered C3 without access to its board-specific IDF project."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0 as build  # noqa: E402
from firmware import board_registry as registry  # noqa: E402


class C3ProfileTest(unittest.TestCase):
    def test_registered_command_stages_companion_and_legacy_storage(self):
        board = registry.find_board(registry.load_boards(ROOT), "xmini-c3-v3")
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "out"
            command, cwd = registry.build_command(ROOT, board, "default", out=out, tirtc_dir="")
            self.assertEqual(command[:2], [sys.executable, "tools/build_3_0.py"])
            self.assertEqual(cwd, ROOT)
            self.assertEqual(command[command.index("--product") + 1], registry.COMPANION)
            subprocess.run([*command, "--generate-only"], cwd=cwd, capture_output=True, check=True)
            project = out / "project"
            config = (project / "generated/xiaotai_3_0.cmake").read_text(encoding="utf-8")
            for line in ('set(XIAOTAI_BOARD_ID "xmini-c3-v3")', 'set(XIAOTAI_GENERATED_BOARD ON)',
                         'set(XIAOTAI_LEGACY_IDENTITY_SPACE "xmini")', 'set(XIAOTAI_LEGACY_WIFI_SPACE "xmini")'):
                self.assertIn(line, config.splitlines())
            defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
            for option in ("NET_PROVISION_PORTAL", "NET_PROVISION_SERIAL",
                           "PORT_MQTT_PAYLOAD_ON_DEMAND", "FRAMEWORK_COMPACT_SUBSCRIBERS"):
                self.assertIn(f"CONFIG_XIAOTAI_{option}=y", defaults)

    def test_shared_project_preserves_boot_layout_and_sdk_settings(self):
        board = ROOT / "boards/xmini/c3-v3/board.json"
        product = ROOT / "products/companion/product.json"
        profile = Path("common/chips/esp32c3")
        with tempfile.TemporaryDirectory() as tmp:
            # Only the shared project and chip profiles are visible to staging.
            idf = Path(tmp) / "idf"
            for name in ("CMakeLists.txt", "main/CMakeLists.txt", "main/main.c"):
                dest = idf / "app" / name
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(build.IDF / "app" / name, dest)
            shutil.copytree(build.IDF / profile, idf / profile)
            with patch.object(build, "IDF", idf):
                target, project = build.stage(board, product, Path(tmp) / "out", None)
            self.assertEqual(target, "esp32c3")
            for name in ("sdkconfig.defaults", "sdkconfig.tirtc", "partitions.csv",
                         "dependencies.lock", "main/idf_component.yml", "main/Kconfig.projbuild"):
                self.assertEqual((project / name).read_bytes(), (idf / profile / name).read_bytes(), name)
            self.assertEqual((project / "main/main.c").read_bytes(), (idf / "app/main/main.c").read_bytes())
            self.assertTrue((project / "generated/xiaotai_board_gen.c").is_file())


if __name__ == "__main__":
    unittest.main()
