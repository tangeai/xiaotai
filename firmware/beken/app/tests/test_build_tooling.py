#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host tests for firmware/beken/app/tools/build.sh and render_kconfig.py."""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

APP_DIR = Path(__file__).resolve().parents[1]
REPO_DIR = APP_DIR.parents[2]
sys.path.insert(0, str(APP_DIR / "tools"))
import render_kconfig  # noqa: E402


class BekenSharedBuildToolingTests(unittest.TestCase):
    def test_render_kconfig_single_panel_touch_and_bssid(self) -> None:
        board = REPO_DIR / "boards/schema/fixtures/lckfb-bk7258-v3.json"
        with tempfile.TemporaryDirectory() as tmp:
            out_ap = Path(tmp) / "ap.config"
            out_cp = Path(tmp) / "cp.config"
            render_kconfig.render(
                board,
                APP_DIR / "ap/config/bk7258_ap/config",
                APP_DIR / "cp/config/bk7258/config",
                out_ap,
                out_cp,
            )
            ap_text = out_ap.read_text(encoding="utf-8")
            cp_text = out_cp.read_text(encoding="utf-8")
            self.assertIn("CONFIG_LCD_SPI_ST7789V2=y", ap_text)
            self.assertIn("# CONFIG_LCD_SPI_GC9D01 is not set", ap_text)
            self.assertIn("CONFIG_DVP_CTRL_POWER_GPIO_ID=9", ap_text)
            self.assertIn("CONFIG_DVP_GC0308=y", ap_text)
            self.assertIn("CONFIG_DVP_GC2145=y", ap_text)
            self.assertIn("# CONFIG_TP is not set", ap_text)
            self.assertIn("CONFIG_BSSID_CONNECT=y", cp_text)
            self.assertIn("CONFIG_LDO3V3_CTRL_GPIO=13", cp_text)

    def test_render_kconfig_dual_panel_no_touch_and_bssid(self) -> None:
        board = REPO_DIR / "boards/schema/fixtures/mgkfb-bk7258-v3.json"
        with tempfile.TemporaryDirectory() as tmp:
            out_ap = Path(tmp) / "ap.config"
            out_cp = Path(tmp) / "cp.config"
            render_kconfig.render(
                board,
                APP_DIR / "ap/config/bk7258_ap/config",
                APP_DIR / "cp/config/bk7258/config",
                out_ap,
                out_cp,
            )
            ap_text = out_ap.read_text(encoding="utf-8")
            cp_text = out_cp.read_text(encoding="utf-8")
            self.assertIn("CONFIG_LCD_SPI_GC9D01=y", ap_text)
            self.assertIn("# CONFIG_LCD_SPI_ST7789V2 is not set", ap_text)
            self.assertIn("CONFIG_DVP_CTRL_POWER_GPIO_ID=49", ap_text)
            self.assertIn("# CONFIG_DVP_GC0308 is not set", ap_text)
            self.assertIn("CONFIG_DVP_GC2145=y", ap_text)
            self.assertIn("CONFIG_QSPI_LINE_MODE=1", ap_text)
            self.assertIn("CONFIG_BSSID_CONNECT=y", cp_text)
            self.assertIn("CONFIG_QSPI=y", cp_text)
            self.assertIn("CONFIG_LDO3V3_CTRL_GPIO=52", cp_text)

    def test_build_sh_argument_validation_and_dry_run(self) -> None:
        build_sh = APP_DIR / "tools/build.sh"
        bad = subprocess.run(["bash", str(build_sh), "--unknown"], capture_output=True, text=True, check=False)
        self.assertEqual(bad.returncode, 2)

        missing = subprocess.run(["bash", str(build_sh), "--dry-run"], capture_output=True, text=True, check=False)
        self.assertEqual(missing.returncode, 2)

        # Dynamically select any compatible product manifest for the board fixture.
        board = REPO_DIR / "boards/schema/fixtures/lckfb-bk7258-v3.json"
        board_data = json.loads(board.read_text(encoding="utf-8"))
        if str(REPO_DIR) not in sys.path:
            sys.path.insert(0, str(REPO_DIR))
        from tools.firmware import product_registry  # noqa: E402

        registry = product_registry.load_interaction_registry(REPO_DIR)
        selected_product = None
        for p in sorted((REPO_DIR / "products").glob("*/product.json")):
            data = json.loads(p.read_text(encoding="utf-8"))
            try:
                product_registry.resolve_product(data, board_data, registry)
                selected_product = p
                break
            except ValueError:
                continue
        self.assertIsNotNone(selected_product)

        with tempfile.TemporaryDirectory() as tmp:
            gen_dir = Path(tmp) / "gen"
            out_dir = Path(tmp) / "out"
            res = subprocess.run(
                [
                    "bash",
                    str(build_sh),
                    "--board",
                    str(board),
                    "--product",
                    str(selected_product),
                    "--variant",
                    "default",
                    "--out",
                    str(out_dir),
                    "--generated-dir",
                    str(gen_dir),
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, msg=res.stderr)
            self.assertIn("DRY_RUN cp_bssid_connect=y", res.stdout)
            self.assertTrue((gen_dir / "xiaotai_3_0.cmake").is_file())
            self.assertTrue((gen_dir / "xiaotai_board_gen.c").is_file())
            self.assertTrue((gen_dir / "xiaotai_sdk_managed.h").is_file())
            # Temporary rendered configs must be cleaned up on exit.
            self.assertEqual(list((APP_DIR / "ap/config/bk7258_ap").glob("*.generated.config")), [])
            self.assertEqual(list((APP_DIR / "cp/config/bk7258").glob("*.generated.config")), [])


if __name__ == "__main__":
    unittest.main()
