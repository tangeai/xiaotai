"""Keep the Waveshare 4.3-inch audio contract anchored to the schema v2 board manifest and HAL driver."""

from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

from firmware.board_registry import find_board, load_boards  # noqa: E402


BOARDS = load_boards(ROOT)


class WaveshareP4AudioContractTest(unittest.TestCase):
    def test_v2_manifest_declares_es7210_tdm4_and_es8311_wiring(self) -> None:
        board = find_board(BOARDS, "waveshare-esp32p4-touch-lcd-43c-v10")
        self.assertEqual(board.data["schema_version"], 2)
        self.assertEqual(board.project_dir, "firmware/esp-idf/app")
        self.assertFalse((ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board_config.h").exists())
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())

        buses = board.data["wiring"]["buses"]
        self.assertEqual(buses["i2s"]["i2s_port"], 1)
        self.assertEqual((buses["i2s"]["mclk_pin"], buses["i2s"]["bclk_pin"], buses["i2s"]["ws_pin"]),
                         (13, 12, 10))
        self.assertEqual((buses["i2s"]["din_pin"], buses["i2s"]["dout_pin"]), (11, 9))

        audio = board.data["wiring"]["devices"]["audio"]
        adc = board.data["wiring"]["devices"]["adc"]
        self.assertEqual(audio["driver"], "es8311")
        self.assertEqual(audio["address"], 0x18)
        self.assertEqual(audio["amp_pin"], 53)
        self.assertEqual(adc["driver"], "es7210")
        self.assertEqual(adc["addresses"], [0x40, 0x41, 0x42, 0x43])
        self.assertEqual((adc["tdm_slots"], adc["mic_slot"], adc["reference_slot"]), (4, 2, 1))

    def test_hal_audio_driver_implements_es7210_probe_and_reference_channel(self) -> None:
        driver = (ROOT / "hal/drivers/esp-idf/audio_es8311.c").read_text(encoding="utf-8")
        self.assertIn("inputs(mic_slots(a) | reference_slot(a))", driver)
        self.assertIn("1U << a->config.reference_slot : 2U", driver)
        self.assertIn("adc_address_count", driver)
        self.assertIn("mic_slot", driver)
        self.assertIn("reference_slot", driver)

    def test_hardware_ir_evidence_exists_under_board_docs(self) -> None:
        board = find_board(BOARDS, "waveshare-esp32p4-touch-lcd-43c-v10")
        rel = board.data["evidence"]["hardware_ir"]
        self.assertEqual(rel, "docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/hardware-ir.json")
        ir = json.loads((ROOT / rel).read_text(encoding="utf-8"))
        self.assertEqual(ir["soc"]["target"], "esp32p4")
        self.assertEqual(ir["soc"]["flash_mb"], 32)


if __name__ == "__main__":
    unittest.main()
