# SPDX-License-Identifier: MIT
"""Strict draft-2020-12 tests for the optional P4 wiring contract."""
import json
from pathlib import Path
import unittest

HERE = Path(__file__).resolve().parent


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


class P4Wiring(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            raise unittest.SkipTest("strict board validation requires jsonschema >= 4.10")
        schema = read(HERE / "board.schema.json")
        Draft202012Validator.check_schema(schema)
        cls.validator = Draft202012Validator(schema)

    def setUp(self):
        # Exercise the public v2 schema in memory, without registering a new board.
        board = {
            "schema_version": 2, "id": "p4-wiring-test", "vendor": "Waveshare",
            "model": "Touch LCD 4.3C", "revision": "V1.0", "platform": "esp-idf",
            "target": "esp32p4", "sdk": {"name": "ESP-IDF", "version": "6.1.1"},
            "project_dir": "firmware/esp-idf/esp32p4", "tier": "T3",
            "resources": {"flash_bytes": 32 << 20, "psram_bytes": 32 << 20},
            "capabilities": ["audio", "buttons", "camera-h264", "display", "touch", "wifi-hosted"],
            "peripherals": {
                "display": {"presence": "required", "kind": "color-lcd", "part": "ST7701",
                            "width": 800, "height": 480, "color_bits": 16},
                "touch": {"presence": "required", "part": "GT911"},
                "microphone": {"presence": "required", "part": "ES7210"},
                "speaker": {"presence": "required", "part": "ES8311"},
                "buttons": {"presence": "required", "count": 2},
                "camera": {"presence": "required", "codec": "h264", "part": "OV5647"},
            },
            "variants": [{"name": "default", "default": True}],
            "migration": {"stage": "board-adapter"},
        }
        # Synthetic second key exercises the mapping past a hardware-only reset.
        board["keys"] = [
            {"name": "boot", "role": "system", "software_readable": True, "as": "main"},
            {"name": "reset", "role": "system", "software_readable": False},
            {"name": "aux1", "role": "user", "software_readable": True},
        ]
        board["wiring"] = {
            "p4": {"revision_min": 100, "cpu_mhz": 360, "partition_layout": "factory-dual-ota"},
            "buses": {
                "i2c": {"port": 1, "sda_pin": 7, "scl_pin": 8, "hz": 400000, "pullup": True},
                "i2s": {"i2s_port": 1, "mclk_pin": 13, "bclk_pin": 12, "ws_pin": 10,
                        "din_pin": 11, "dout_pin": 9},
                "sdio": {"clk_pin": 18, "cmd_pin": 19, "data_pins": [14, 15, 16, 17],
                         "reset_pin": 54, "reset_active_level": "high", "slave_version": "2.13.1"},
                "dsi": {"lanes": 2, "lane_mbps": 500, "ldo_channel": 3, "ldo_mv": 2500},
            },
            "devices": {
                "display": {"driver": "st7701", "pixel_clock_hz": 30000000, "format": "rgb565",
                            "buffers": 2, "hbp": 42, "hsync": 12, "hfp": 42,
                            "vbp": 2, "vsync": 8, "vfp": 60, "rotation": 90,
                            "reset_pin": 27, "backlight_pin": 26, "backlight_hz": 5000,
                            "backlight_active_low": True},
                "touch": {"driver": "gt911", "address": 0x5D, "alternate_address": 0x14,
                          "polling": True},
                "audio": {"driver": "es8311", "amp_pin": 53, "mic_gain_db": 30, "address": 0x18},
                "adc": {"driver": "es7210", "addresses": [0x40, 0x41, 0x42, 0x43],
                        "tdm_slots": 4, "mic_slot": 2, "reference_slot": 1},
                "network": {"driver": "hosted"},
                "buttons": [{"driver": "button_gpio", "pin": pin, "active_low": True, "pullup": True}
                            for pin in (35, 4)],
            },
        }
        self.board = board
        self.wiring = board["wiring"]
        self.buses = self.wiring["buses"]
        self.devices = self.wiring["devices"]

    def test_registered_manifests_and_other_platform_drafts(self):
        for path in [*HERE.parent.glob("*/*/board.json"), *HERE.glob("fixtures/*.json")]:
            with self.subTest(path=path):
                self.validator.validate(read(path))

    def test_dsi_rotation_and_power(self):
        for degrees in (0, 90, 180, 270):
            self.devices["display"]["rotation"] = degrees
            self.validator.validate(self.board)
        del self.buses["dsi"]["ldo_channel"]
        self.assertFalse(self.validator.is_valid(self.board))
        del self.buses["dsi"]["ldo_mv"]
        self.validator.validate(self.board)
        del self.buses["dsi"]
        self.assertFalse(self.validator.is_valid(self.board))

    def test_optional_touch_and_address_order(self):
        touch = self.devices["touch"]
        touch.update(address=0x14, alternate_address=0x5D, polling=False, int_pin=5)
        self.validator.validate(self.board)
        del touch["int_pin"]
        self.assertFalse(self.validator.is_valid(self.board))
        del self.devices["touch"], self.board["peripherals"]["touch"]
        self.board["capabilities"].remove("touch")
        self.validator.validate(self.board)

    def test_adc_slots_are_physical_and_distinct(self):
        adc = self.devices["adc"]
        adc["addresses"] = [0x43]
        for slot in range(4):
            adc.update(mic_slot=slot, reference_slot=(slot + 1) % 4)
            self.validator.validate(self.board)
            adc["reference_slot"] = slot
            self.assertFalse(self.validator.is_valid(self.board))
        adc.update(mic_slot=2, reference_slot=1)
        self.devices["audio"]["adc_address"] = 0x40
        self.assertFalse(self.validator.is_valid(self.board))

    def test_p4_target_and_reset_polarity(self):
        self.buses["sdio"]["reset_active_level"] = "low"
        self.validator.validate(self.board)
        self.wiring["p4"]["partition_layout"] = "legacy-dual-ota"
        self.validator.validate(self.board)
        self.board["target"] = "esp32s3"
        self.assertFalse(self.validator.is_valid(self.board))
        del self.wiring["p4"]
        self.assertFalse(self.validator.is_valid(self.board))

    def test_display_and_touch_are_independent(self):
        del self.devices["display"], self.board["peripherals"]["display"]
        self.board["capabilities"].remove("display")
        self.assertFalse(self.validator.is_valid(self.board))
        del self.buses["dsi"]
        self.validator.validate(self.board)
        self.board["capabilities"].remove("touch")
        self.assertFalse(self.validator.is_valid(self.board))

    def test_required_panel_and_capture_fields(self):
        for obj, field in ((self.devices["display"], "backlight_hz"),
                           (self.devices["display"], "vsync"),
                           (self.devices["adc"], "reference_slot"),
                           (self.devices["adc"], "mic_slot"),
                           (self.devices["touch"], "address")):
            with self.subTest(field=field):
                value = obj.pop(field)
                self.assertFalse(self.validator.is_valid(self.board))
                obj[field] = value

    def test_gpio_inputs_follow_readable_keys(self):
        self.validator.validate(self.board)
        self.board["peripherals"]["buttons"]["count"] = 1
        self.assertFalse(self.validator.is_valid(self.board))
        self.board["keys"].pop()
        self.devices["buttons"] = self.devices["buttons"][0]
        self.validator.validate(self.board)

    def test_invalid_fields(self):
        self.validator.validate(self.board)
        for obj, field, values in (
            (self.wiring["p4"], "revision_min", [True, -1, 10000]),
            (self.wiring["p4"], "cpu_mhz", [False, 0, 400, 999]),
            (self.wiring["p4"], "partition_layout", [True, "unknown"]),
            (self.board["resources"], "flash_bytes", [True, 32, 4194304]),
            (self.buses["sdio"], "reset_active_level", [True, 1, "up"]),
            (self.buses["sdio"], "slave_version", [False, "2.13", "2.13.1\n"]),
            (self.buses["dsi"], "lanes", [True, 0, 3]),
            (self.buses["dsi"], "lane_mbps", [False, 0, 65536]),
            (self.buses["dsi"], "ldo_channel", [True, 0, 7]),
            (self.buses["dsi"], "ldo_mv", [True, 0, 5000]),
            (self.devices["display"], "rotation", [False, 45, 360]),
            (self.devices["display"], "format", [True, "rgb888"]),
            (self.devices["display"], "buffers", [True, 0, 4]),
            (self.devices["display"], "reset_pin", [True, -2, 55]),
            (self.devices["display"], "backlight_pin", [True, 55]),
            *[(self.devices["display"], key, [True, 0, 80000001])
              for key in ("pixel_clock_hz", "backlight_hz", "hbp", "hsync", "hfp", "vbp", "vsync", "vfp")],
            (self.devices["touch"], "driver", ["other"]),
            (self.devices["touch"], "address", [True, 0x14, 0x38, 128]),
            (self.devices["touch"], "alternate_address", [True, 0x5D, 0x80]),
            (self.devices["touch"], "polling", [1, "true"]),
            (self.devices["adc"], "driver", ["es8311"]),
            (self.devices["adc"], "addresses", [[], [True], [0x40, 0x40], [0x44], [0x80]]),
            (self.devices["adc"], "tdm_slots", [True, 2, 5]),
            (self.devices["adc"], "mic_slot", [True, -1, 4]),
            (self.devices["adc"], "reference_slot", [False, -1, 4]),
            (self.devices["buttons"][1], "pin", [False, -1, 62, 35]),
            (self.devices, "buttons", [[], True]),
        ):
            for value in values:
                with self.subTest(field=field, value=value):
                    original = obj[field]
                    try:
                        obj[field] = value
                        self.assertFalse(self.validator.is_valid(self.board))
                    finally:
                        obj[field] = original


if __name__ == "__main__":
    unittest.main()
