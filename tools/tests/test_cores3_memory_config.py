"""Check generated CoreS3 defaults, not the effective IDF config or boot.

Hardware oracle: CoreS3 schematic v1.0 page 3, U7 has only SIO0..SIO3.
"""
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import build_3_0  # noqa: E402

BOARD = ROOT / "boards/m5stack/cores3-lite/board.json"
PRODUCT = ROOT / "products/companion/product.json"


def config_values(path):
    return dict(line.split("=", 1) for line in path.read_text(encoding="utf-8").splitlines()
                if line.startswith("CONFIG_") and "=" in line)


class CoreS3MemoryConfigTest(unittest.TestCase):
    def test_quad_voice_links_desk_and_status_panel_only(self):
        with tempfile.TemporaryDirectory() as directory:
            voice = ROOT / "products/voice-companion/product.json"
            _, project = build_3_0.stage(BOARD, voice, Path(directory), None)
            fragment = (project / "main/quad_state.lf").read_text(encoding="utf-8")
            self.assertNotIn("xiaotai_companion_ui", fragment)
            self.assertIn("archive: libxiaotai_desk.a", fragment)
            self.assertIn("archive: libxiaotai_status_panel.a", fragment)
            self.assertEqual([line.split()[0] for line in fragment.splitlines() if "(quad_state)" in line],
                             ["live_business:s_live", "live_business:g_live_variant", "view_model:s_view",
                              "live_session_ai:s_ai_wire_msg", "live_session_ai:s_ai_scratch",
                              "live_session_ai:s_ai_turn", "live_screen:s_ui_app_screen"])

    def test_quad_pruned_features(self):
        gen = build_3_0.gen
        resolve = gen.product_registry.resolve_product
        for disabled in ({"room"}, {"call", "video_call", "wechat"}, {"ai_talk"}):
            def prune(*args, **kwargs):
                product = resolve(*args, **kwargs)
                product["features"] = [f for f in product["features"] if f not in disabled]
                return product

            with self.subTest(disabled=disabled), tempfile.TemporaryDirectory() as directory, \
                    patch.object(gen.product_registry, "resolve_product", prune):
                _, project = build_3_0.stage(BOARD, PRODUCT, Path(directory), None)
                fragment = (project / "main/quad_state.lf").read_text(encoding="utf-8")
                lvgl = "call" not in disabled and "ai_talk" not in disabled
                self.assertEqual("s_member_stage" in fragment, lvgl and "room" not in disabled)
                # Without CALL or AI_TALK the project omits the entire LVGL component.
                self.assertEqual("libxiaotai_companion_ui.a" in fragment, lvgl)
                self.assertEqual("s_recent_stage" in fragment, lvgl)
                self.assertEqual("s_contacts_stage" in fragment, lvgl)
                self.assertEqual("s_ai_scratch" in fragment, "ai_talk" not in disabled)

    def test_quad_places_only_selected_state_in_external_bss(self):
        with tempfile.TemporaryDirectory() as directory:
            _, project = build_3_0.stage(BOARD, PRODUCT, Path(directory), None)
            main = project / "main"
            fragment = main / "quad_state.lf"
            self.assertTrue(fragment.is_file())
            self.assertIn("LDFRAGMENTS", (main / "CMakeLists.txt").read_text(encoding="utf-8"))
            entries = {line.split()[0] for line in fragment.read_text(encoding="utf-8").splitlines()
                       if "(quad_state)" in line}
            self.assertEqual(entries, {
                "live_business:s_live", "live_business:g_live_variant", "view_model:s_view",
                "live_session_ai:s_ai_wire_msg", "live_session_ai:s_ai_scratch", "live_session_ai:s_ai_turn",
                "live_screen:s_ui_app_screen",
                "companion_ui:s_state", "companion_ui:s_member_stage",
                "companion_contacts:s_recent_stage", "companion_contacts:s_contacts_stage",
            })

    def test_octal_s3_enables_psram_offload_and_state_fragment(self):
        with tempfile.TemporaryDirectory() as directory:
            board = ROOT / "boards/lckfb/szpi-esp32s3/board.json"
            _, project = build_3_0.stage(board, PRODUCT, Path(directory), None)
            values = config_values(project / "sdkconfig.defaults")
            defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8")
            self.assertEqual(values.get("CONFIG_SPIRAM"), "y")
            self.assertEqual(values.get("CONFIG_SPIRAM_MODE_OCT"), "y")
            self.assertNotEqual(values.get("CONFIG_SPIRAM_MODE_QUAD"), "y")
            self.assertEqual(values.get("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY"), "y")
            self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL"), "64")
            self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"), "131072")
            for option in ("ESP_WIFI_IRAM_OPT", "ESP_WIFI_RX_IRAM_OPT"):
                self.assertIn(f"# CONFIG_{option} is not set", defaults)
            fragment = project / "main/quad_state.lf"
            self.assertTrue(fragment.is_file())
            entries = {line.split()[0] for line in fragment.read_text(encoding="utf-8").splitlines()
                       if "(quad_state)" in line}
            self.assertEqual(entries, {
                "live_business:s_live", "live_business:g_live_variant", "view_model:s_view",
                "live_session_ai:s_ai_wire_msg", "live_session_ai:s_ai_scratch", "live_session_ai:s_ai_turn",
                "live_screen:s_ui_app_screen",
                "companion_ui:s_state", "companion_ui:s_member_stage",
                "companion_contacts:s_recent_stage", "companion_contacts:s_contacts_stage",
            })

    def test_no_psram_s3_omits_state_fragment_and_disables_spiram(self):
        defaults = (ROOT / "firmware/esp-idf/common/chips/esp32s3/sdkconfig.defaults").read_text(encoding="utf-8")
        out = build_3_0.product_build.psram_defaults(defaults, {"psram_bytes": 0, "octal_memory": False})
        self.assertIn("# CONFIG_SPIRAM is not set", out)
        self.assertNotIn("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64", out)
        self.assertNotIn("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y", out)

    def test_status_panel_mapping_omitted_when_component_absent(self):
        gen = build_3_0.gen
        board, product = gen.validate(ROOT, ROOT / "boards/lckfb/szpi-esp32s3/board.json", PRODUCT)
        fragment = build_3_0._quad_state(
            ROOT / "firmware/esp-idf/app/main", board, product, components={"xiaotai_desk"},
        )
        self.assertNotIn("libxiaotai_status_panel.a", fragment)
        self.assertNotIn("s_ui_app_screen", fragment)

    def test_fresh_defaults_match_four_data_wire_psram(self):
        with tempfile.TemporaryDirectory() as directory:
            _, project = build_3_0.stage(BOARD, PRODUCT, Path(directory), None)
            values = config_values(project / "sdkconfig.defaults")
            defaults = (project / "sdkconfig.defaults").read_text(encoding="utf-8")
        self.assertEqual(values.get("CONFIG_SPIRAM"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_MODE_QUAD"), "y",
                         "U7 is Quad PSRAM; Octal aborts before app_main")
        self.assertNotEqual(values.get("CONFIG_SPIRAM_MODE_OCT"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY"), "y")
        self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL"), "64")
        self.assertEqual(values.get("CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL"), "131072")
        self.assertEqual(values.get("CONFIG_XIAOTAI_UI_TASK_PRIORITY"), "5")
        self.assertEqual(values.get("CONFIG_XIAOTAI_UI_TASK_CORE"), "0")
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
            self.assertEqual(retained.read_text(encoding="utf-8"), octal)


if __name__ == "__main__":
    unittest.main()
