# SPDX-License-Identifier: MIT
"""Stage the registered C3 without access to its board-specific IDF project."""
from pathlib import Path
import shutil
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0 as build  # noqa: E402


class C3ProfileTest(unittest.TestCase):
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
