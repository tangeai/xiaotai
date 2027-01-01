"""Check that the P4 4.3C schema v2 config enables cache-safe DSI/CSI ISR, OTA rollback, and SPIRAM defaults."""
from pathlib import Path
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402
from build_3_0 import stage  # noqa: E402


class P4OtaDisplay(unittest.TestCase):
    def test_board_enables_cache_safe_display_and_rollback_defaults(self):
        board = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        files = gen.render(ROOT, board, product)
        defaults = files["xiaotai_p4.defaults"].decode("ascii").splitlines()
        self.assertIn("CONFIG_LCD_DSI_ISR_CACHE_SAFE=y", defaults)
        self.assertIn("CONFIG_CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE=y", defaults)
        self.assertIn("CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y", defaults)

    def test_p4_profile_enables_spiram_hosted_csi_and_lwip_defaults(self):
        p4_defaults = (
            ROOT / "firmware/esp-idf/common/chips/esp32p4/sdkconfig.defaults"
        ).read_text(encoding="utf-8").splitlines()
        for line in (
            "CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64",
            "CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072",
            "CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y",
            "CONFIG_NVS_ALLOCATE_CACHE_IN_SPIRAM=y",
            "CONFIG_MBEDTLS_EXTERNAL_MEM_ALLOC=y",
            "CONFIG_MBEDTLS_DYNAMIC_BUFFER=y",
            "CONFIG_ESP_HOSTED_DFLT_TASK_FROM_SPIRAM=y",
            "CONFIG_CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE=y",
            "CONFIG_LWIP_TCP_SND_BUF_DEFAULT=65534",
            "CONFIG_LWIP_TCP_WND_DEFAULT=65534",
            "CONFIG_LWIP_TCP_RECVMBOX_SIZE=64",
            "CONFIG_LWIP_UDP_RECVMBOX_SIZE=64",
            "CONFIG_LWIP_TCPIP_RECVMBOX_SIZE=64",
            "CONFIG_LWIP_TCP_SACK_OUT=y",
            "CONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS=4",
            "CONFIG_XIAOTAI_NET_PROVISION_PORTAL=y",
            "CONFIG_XIAOTAI_NET_PROVISION_SERIAL=y",
        ):
            self.assertIn(line, p4_defaults)
        self.assertNotIn("CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=196608", p4_defaults)

        s3_defaults = (
            ROOT / "firmware/esp-idf/common/chips/esp32s3/sdkconfig.defaults"
        ).read_text(encoding="utf-8").splitlines()
        self.assertNotIn("CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL=64", s3_defaults)
        self.assertNotIn("CONFIG_ESP_HOSTED_DFLT_TASK_FROM_SPIRAM=y", s3_defaults)
        # A new or erased board has no other way onto a network.
        self.assertIn("CONFIG_XIAOTAI_NET_PROVISION_PORTAL=y", s3_defaults)
        self.assertIn("CONFIG_XIAOTAI_NET_PROVISION_SERIAL=y", s3_defaults)

    def test_xmini_can_provision_on_first_boot(self):
        board = ROOT / "boards/xmini/c3-v3/board.json"
        with tempfile.TemporaryDirectory() as tmp:
            _, project = stage(board, ROOT / "products/companion/product.json", Path(tmp) / "out", None)
            wiring = (project / "generated/xiaotai_board_gen.c").read_text(encoding="ascii")
            settings = (project / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines()
        for method in ("PORTAL", "SERIAL"):
            with self.subTest(method=method):
                self.assertIn(f"XIAOTAI_PROVISION_{method}", wiring)
                self.assertIn(f"CONFIG_XIAOTAI_NET_PROVISION_{method}=y", settings)

    def test_dsi_dpi_color_done_isr_callback_is_iram_safe(self):
        src = (ROOT / "port/esp-idf/dsi_idf.c").read_text(encoding="utf-8")
        self.assertIn('#include "esp_attr.h"', src)
        signature = "static bool IRAM_ATTR on_dpi_color_done("
        self.assertIn(signature, src)
        callback = src.split(signature, 1)[1].split("\n}", 1)[0]
        self.assertNotIn("xiaotai_time_us", callback)
        self.assertNotRegex(callback, r"\bxSemaphoreGive\s*\(")  # xQueueGenericSend lives in flash
        self.assertIn("#if defined(CONFIG_ESP_TIMER_IN_IRAM) && CONFIG_ESP_TIMER_IN_IRAM", callback)
        self.assertIn("esp_timer_get_time()", callback)


if __name__ == "__main__":
    unittest.main()
