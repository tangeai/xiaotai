import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "platforms" / "desktop" / "src" / "desktop_ui_logic.c"
TEST_SRC = ROOT / "tools" / "tests" / "test_desktop_ui_logic.c"
FIXTURE_INC = ROOT / "tools" / "tests" / "fixtures" / "desktop"


class DesktopUiLogicTest(unittest.TestCase):
    def test_ui_gating_and_expression_geometry(self) -> None:
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        self.assertIsNotNone(cc, "C compiler required")
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "test_desktop_ui_logic"
            subprocess.run(
                [
                    cc,
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    f"-I{FIXTURE_INC}",
                    f"-I{ROOT / 'platforms' / 'desktop' / 'include'}",
                    f"-I{ROOT / 'product' / 'include'}",
                    str(TEST_SRC),
                    str(SRC),
                    "-o",
                    str(binary),
                ],
                check=True,
            )
            subprocess.run([str(binary)], check=True)


if __name__ == "__main__":
    unittest.main()
