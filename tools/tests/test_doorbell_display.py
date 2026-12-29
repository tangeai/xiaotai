# SPDX-License-Identifier: MIT
"""Run each standalone doorbell home through the device side of its generated sink."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from generate_3_0_config import render


class DoorbellDisplay(unittest.TestCase):
    def test_display_boards(self):
        for path in sorted((ROOT / "boards").rglob("board.json")):
            board = json.loads(path.read_text())
            if board["schema_version"] != 2 or "display" not in board["capabilities"]:
                continue
            with self.subTest(board=board["id"]), tempfile.TemporaryDirectory() as tmp:
                product = ROOT / "products/doorbell/product.json"
                files = render(ROOT, path, product)
                self.assertNotIn("xiaotai_home.c", files)
                if board["platform"] != "esp-idf":
                    continue
                self.assertIn(b"xiaotai_esp_app", files["xiaotai_3_0.cmake"])
                external = Path(tmp) / "product.json"
                external.write_bytes(product.read_bytes())
                files = render(ROOT, path, external)
                for name, data in files.items():
                    (Path(tmp) / name).write_bytes(data)
                spec = board["wiring"]["devices"]["display"]
                driver = spec["driver"]
                args = ["cc", "-std=c11", "-DESP_PLATFORM", "-I", tmp, "-I.",
                        "-Iport/host/include", "-Iport/include", "-Ihal/include", "-Icommon/framework/include",
                        "-Iapp/status_panel/include", "-Iapp/status_panel/src", "-Ihal/drivers/include",
                        Path(tmp) / "xiaotai_home.c", Path(tmp) / "xiaotai_display_adapter.c",
                        Path(__file__).with_name("doorbell_display.c"), "app/status_panel/src/touch_ui.c",
                        "-DXIAOTAI_STATUS_PANEL_CJK=0", "app/status_panel/src/status_panel_cjk.c",
                        "app/status_panel/src/status_panel_font.c"]
                if driver == "co5300":
                    args += ["-DCO5300", "-Ihal/drivers/esp-idf", "-Ihal/drivers/assembly",
                             "hal/drivers/esp-idf/display_co5300.c", f'-DGAP={spec.get("gap_x", 0)}',
                             f'-DTRANSFER={spec["transfer_pixels"]}']
                elif driver == "st7701":
                    args += ["-DST7701", "-D_POSIX_C_SOURCE=200809L", "-pthread", "port/host/mem.c",
                             "hal/adapters/display_st7701.c", "hal/drivers/st7701/st7701.c",
                             f'-DROTATION={spec["rotation"]}']
                else:
                    self.assertIn(driver, ("st7789", "st7796", "ili9342c", "ssd1306"))
                exe = Path(tmp) / "frame"
                subprocess.run([*args, "-o", exe], cwd=ROOT, check=True)
                subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
