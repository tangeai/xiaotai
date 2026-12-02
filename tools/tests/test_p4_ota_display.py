"""Check that the P4 board build keeps display and camera DMA available during OTA."""
from pathlib import Path
import re
import unittest


PROJECT = (Path(__file__).resolve().parents[2] /
           "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c")


class P4OtaDisplay(unittest.TestCase):
    def test_board_enables_cache_safe_display_and_camera_interrupts(self):
        defaults = (PROJECT / "sdkconfig.defaults").read_text().splitlines()
        for option in ("LCD_DSI_ISR_CACHE_SAFE", "CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE"):
            with self.subTest(option=option):
                self.assertIn(f"CONFIG_{option}=y", defaults)

    def test_board_links_camera_dma_transfer_setup_in_internal_memory(self):
        hardware = PROJECT / "components/p4_hardware"
        cmake = (hardware / "CMakeLists.txt").read_text()
        fragments = re.findall(r'LDFRAGMENTS\s+"([^"]+)"', cmake)
        mappings = "\n".join((hardware / name).read_text() for name in fragments)
        self.assertRegex(mappings, r"archive:\s*libesp_driver_dma\.a\s+entries:\s+"
                         r"(?:if CAM_CTLR_MIPI_CSI_ISR_CACHE_SAFE = y:\s+)?"
                         r"dw_gdma:\s+dw_gdma_channel_config_transfer\s+\(noflash\)")


if __name__ == "__main__":
    unittest.main()
