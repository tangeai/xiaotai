"""ESP-IDF products must consume reusable platform components canonically."""

from __future__ import annotations

import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]


class EspPlatformComponentsTest(unittest.TestCase):

    def test_captive_portal_matches_the_product_two_step_flow(self) -> None:
        source = (
            ROOT / "platforms/esp-idf/components/wifi_manager/src/wifi_manager.c"
        ).read_text()
        self.assertIn("小钛联网助手", source)
        self.assertIn("选择家庭 Wi-Fi", source)
        self.assertIn("重新选择 Wi-Fi", source)
        self.assertIn("连接此 Wi-Fi", source)
        self.assertIn('uri = "/api/wifi/scan"', source)
        self.assertIn("esp_wifi_scan_start", source)
        self.assertIn('uri = "/hotspot-detect.html"', source)
        self.assertNotIn("TiRTC 设备配网", source)
        self.assertNotIn("保存并重启", source)

    def test_runtime_config_has_one_platform_implementation(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/runtime_config"
        self.assertTrue((canonical / "src/runtime_config.c").is_file())
        self.assertTrue((canonical / "include/runtime_config.h").is_file())

    def test_platform_component_does_not_depend_on_a_board_project(self) -> None:
        component = ROOT / "platforms/esp-idf/components/runtime_config"
        contents = "\n".join(
            path.read_text() for path in component.rglob("*") if path.is_file()
        )
        self.assertNotIn("firmware/esp-idf/", contents)

    def test_full_platform_client_is_not_owned_by_szpi_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/platform_client"
        self.assertTrue((canonical / "src/platform_client.c").is_file())
        self.assertTrue((canonical / "include/platform_client.h").is_file())

    def test_button_policy_uses_board_adapters(self) -> None:
        contract = (
            ROOT / "platforms/common/include/xiaotai_board_button.h"
        ).read_text()
        policy = (
            ROOT / "platforms/esp-idf/components/starter_button/src/starter_button.c"
        ).read_text()
        self.assertIn("xiaotai_board_button_adapter_t", contract)
        self.assertIn("xiaotai_board_button_adapter()", policy)
        self.assertNotIn("GPIO_NUM_", policy)

    def test_full_tirtc_adapter_is_not_owned_by_szpi_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_tirtc"
        self.assertTrue((canonical / "src/starter_tirtc.c").is_file())
        self.assertTrue((canonical / "include/starter_tirtc.h").is_file())

    def test_full_console_is_not_owned_by_szpi_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_console"
        self.assertTrue((canonical / "src/starter_console.c").is_file())
        self.assertTrue((canonical / "include/starter_console.h").is_file())

    def test_full_runtime_is_not_owned_by_szpi_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_runtime"
        self.assertTrue((canonical / "src/starter_runtime.c").is_file())
        self.assertTrue((canonical / "include/starter_runtime.h").is_file())

    def test_esp_runtimes_use_the_public_product_session_state_machine(self) -> None:
        public_source = "product/src/xiaotai_runtime.c"
        runtime_components = (
            ROOT / "platforms/esp-idf/components/starter_runtime",
        )
        for component in runtime_components:
            cmake = (component / "CMakeLists.txt").read_text()
            header = (component / "include/starter_runtime.h").read_text()
            source = (component / "src/starter_runtime.c").read_text()
            self.assertIn(public_source, cmake)
            self.assertIn('#include "xiaotai_runtime.h"', header)
            self.assertIn("xiaotai_runtime_t s_session", source)
            self.assertNotIn("s_session_generation", source)
            self.assertNotIn("s_call_pending_deadline_ms", source)
            business_logic = source.split(
                "starter_runtime_status_t starter_runtime_status", 1
            )[0]
            self.assertNotRegex(
                business_logic,
                r"atomic_load(?:_explicit)?\([^;]*s_public_state",
            )

    def test_full_wifi_manager_is_not_owned_by_szpi_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/wifi_manager"
        for relative in (
            "src/wifi_manager.c",
            "src/captive_dns.c",
            "src/captive_dns.h",
            "include/wifi_manager.h",
        ):
            self.assertTrue((canonical / relative).is_file())

    def test_product_composition_root_is_canonical(self) -> None:
        canonical = ROOT / "platforms/esp-idf/main"
        self.assertTrue((canonical / "app_main.c").is_file())
        self.assertTrue((canonical / "Kconfig.projbuild").is_file())

    def test_shared_media_algorithms_are_not_owned_by_a_board_project(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_media_common"
        for relative in (
            "include/starter_media.h",
            "include/starter_aec.h",
            "include/starter_audio_resampler.h",
            "include/starter_preroll.h",
            "include/starter_signal_level.h",
            "src/starter_aec.c",
            "src/starter_audio_resampler.c",
            "src/starter_preroll.c",
        ):
            self.assertTrue((canonical / relative).is_file())

    def test_voice_engine_is_canonical_with_target_owned_models(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_voice"
        for relative in (
            "include/starter_voice.h",
            "src/starter_voice.c",
            "src/wake_backend.cpp",
            "src/wake_window.h",
            "vendor/mel_extractor.c",
            "vendor/mel_filterbank.h",
        ):
            self.assertTrue((canonical / relative).is_file())

    def test_product_ui_is_canonical_with_board_injected_display(self) -> None:
        canonical = ROOT / "platforms/esp-idf/components/starter_product"
        for relative in (
            "include/starter_product.h",
            "src/starter_product.c",
            "src/ui_font_cn_16.c",
            "src/ui_font_cn_24.c",
        ):
            self.assertTrue((canonical / relative).is_file())

    def test_repository_owns_shared_host_and_i2c_gates(self) -> None:
        host_runner = ROOT / "tools/run_host_tests.sh"
        i2c_gate = ROOT / "tools/check_esp_idf_i2c_driver_family.sh"
        self.assertTrue(host_runner.is_file())
        self.assertTrue(i2c_gate.is_file())

    def test_p4_downlink_renderer_is_family_owned(self) -> None:
        family = ROOT / "platforms/esp-idf/waveshare_p4"
        self.assertTrue((family / "call_video_renderer.c").is_file())
        self.assertTrue((family / "call_video_renderer.h").is_file())
        source_set = (family / "component_sources.cmake").read_text()
        self.assertIn('${xiaotai_platform}/call_video_renderer.c', source_set)
        self.assertNotIn('${ref}/services/call_video_renderer.c', source_set)

    def test_p4_legacy_product_tree_cannot_reenter_the_build(self) -> None:
        """Keep the retained pre-migration tree as reference-only code.

        Both P4 directories still contain their original product implementation
        while board HIL is pending.  The active build must remain the canonical
        composition root plus the explicit family/board media source set; a
        broad source glob would silently restore a second product implementation.
        """
        family_sources = (
            ROOT / "platforms/esp-idf/waveshare_p4/component_sources.cmake"
        ).read_text()
        for relative in (
            "drivers/display/display_driver.c",
            "media/camera_pipeline.c",
            "media/media_governor.c",
        ):
            self.assertIn(f'${{ref}}/{relative}', family_sources)

        forbidden_fragments = (
            "${ref}/application/",
            "${ref}/connectivity/",
            "${ref}/protocols/",
            "${ref}/services/ai_chat",
            "${ref}/services/device",
            "${ref}/services/rtc_media_bridge",
            "${ref}/services/wechat_voip/",
            "${ref}/ui/",
        )
        for fragment in forbidden_fragments:
            self.assertNotIn(fragment, family_sources)


if __name__ == "__main__":
    unittest.main()
