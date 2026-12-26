# SPDX-License-Identifier: MIT
"""Strict draft-2020-12 tests for the optional P4 wiring and coprocessors contracts."""
import copy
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

    def _c6_coprocessor(self, **overrides):
        entry = {
            "target": "esp32c6",
            "module": "ESP32-C6-MINI-1-N4",
            "flash_bytes": 4 << 20,
            "roles": ["wifi", "ble", "thread"],
            "transport": {
                "bus": "sdio",
                "mode": "streaming",
                "clock_khz": 40000,
                "bus_width": 4,
            },
            "firmware": {
                "stack": "esp-hosted",
                "protocol_version": "2.13.1",
                "app_project": "eh_cp_wifi_sta",
                "provisioning": "factory-updater",
            },
        }
        entry.update(overrides)
        return entry

    def _board_with_coprocessors(self, coprocessors=None, *, network_ref="c6"):
        board = copy.deepcopy(self.board)
        board["wiring"]["buses"]["sdio"].pop("slave_version", None)
        board["coprocessors"] = {"c6": self._c6_coprocessor()} if coprocessors is None else coprocessors
        if network_ref is not None:
            board["wiring"]["devices"]["network"]["coprocessor"] = network_ref
        return board

    def test_coprocessors_valid_single_and_multi_module(self):
        # P4 4.3C: C6 over SDIO + factory-updater + factory-dual-ota + network reference.
        self.validator.validate(self._board_with_coprocessors())

        # All official ESP-Hosted targets and supported transport/provisioning combinations.
        for target in ("esp32", "esp32s2", "esp32s3", "esp32c2", "esp32c3", "esp32c5", "esp32c6", "esp32c61"):
            with self.subTest(esp_hosted_target=target):
                co = self._c6_coprocessor(target=target)
                self.validator.validate(self._board_with_coprocessors({"c6": co}))

        # P4 + C5 (1-bit packet SDIO, partition-ota) and P4 + C3 (SPI / SPI-HD, http-ota).
        for key, target, transport, provisioning in (
            ("c5_wifi", "esp32c5", {"bus": "sdio", "mode": "packet", "bus_width": 1}, "partition-ota"),
            ("c3-spi", "esp32c3", {"bus": "spi", "clock_khz": 20000}, "http-ota"),
            ("c3_hd", "esp32c3", {"bus": "spi-hd"}, "manual"),
        ):
            with self.subTest(key=key, target=target):
                co = {
                    "target": target,
                    "roles": ["wifi"],
                    "transport": transport,
                    "firmware": {"stack": "esp-hosted", "protocol_version": "2.13.1", "provisioning": provisioning},
                }
                self.validator.validate(self._board_with_coprocessors({key: co}, network_ref=key))

        # P4 3.5 style board without wiring.p4 and manual provisioning.
        p4_35 = self._board_with_coprocessors({
            "c6": {
                "target": "esp32c6",
                "roles": ["wifi", "ble"],
                "transport": {"bus": "sdio"},
                "firmware": {"stack": "esp-hosted", "protocol_version": "2.13.1", "provisioning": "manual"},
            }
        })
        del p4_35["wiring"]["p4"]
        self.validator.validate(p4_35)

        # Dual-module coexistence: C6 (esp-hosted SDIO) + 4G Cat.1 modem (at-modem UART, no protocol_version).
        dual = self._board_with_coprocessors({
            "c6": self._c6_coprocessor(),
            "lte": {
                "target": "ec800m",
                "module": "EC800M-CN",
                "roles": ["cellular", "gpio"],
                "transport": {"bus": "uart"},
                "firmware": {"stack": "at-modem", "provisioning": "manual"},
            },
        })
        self.validator.validate(dual)

        # Third-party Wi-Fi / USB / esp-at / custom-rpc modules without forced ESP-Hosted target enum.
        for stack, target, bus, roles, proto in (
            ("esp-at", "wifi190", "uart", ["wifi"], None),
            ("at-modem", "ec800m-cn", "usb", ["cellular"], "1.0.0"),
            ("custom-rpc", "bk7238", "spi", ["wifi", "gpio"], None),
        ):
            with self.subTest(stack=stack, target=target):
                fw = {"stack": stack, "provisioning": "manual"}
                if proto is not None:
                    fw["protocol_version"] = proto
                board = self._board_with_coprocessors({
                    "c6": self._c6_coprocessor(),
                    "aux": {"target": target, "roles": roles, "transport": {"bus": bus}, "firmware": fw},
                })
                self.validator.validate(board)

    def test_coprocessors_rejected_in_schema_v1(self):
        # Keep the v1 contract covered even after all registered boards migrate to v2.
        v1_board = {
            "schema_version": 1, "id": "schema-v1-test", "vendor": "Test",
            "model": "Legacy", "revision": None, "platform": "esp-idf",
            "target": "esp32s3", "sdk": {"name": "ESP-IDF", "version": "6.1.1"},
            "project_dir": "firmware/esp-idf/schema-v1-test",
            "resources": {"flash_bytes": 8 << 20, "psram_bytes": 0},
            "capabilities": ["buttons"],
            "variants": [{
                "name": "default", "default": True,
                "interaction_profile": "headless-key", "layout_profile": "none",
            }],
            "migration": {"stage": "legacy-project"},
        }
        self.assertEqual(v1_board["schema_version"], 1)
        self.validator.validate(v1_board)
        v1_board["coprocessors"] = {"c6": self._c6_coprocessor()}
        self.assertFalse(self.validator.is_valid(v1_board))

    def test_coprocessors_invalid_fields_and_stack_rules(self):
        # Empty coprocessors object and invalid map keys.
        for bad_map in (
            {},
            {"C6": self._c6_coprocessor()},
            {"1c6": self._c6_coprocessor()},
            {"_c6": self._c6_coprocessor()},
            {"-c6": self._c6_coprocessor()},
            {"c6.0": self._c6_coprocessor()},
            {"c6\n": self._c6_coprocessor()},
            {"": self._c6_coprocessor()},
        ):
            with self.subTest(bad_map_keys=list(bad_map)):
                self.assertFalse(self.validator.is_valid(self._board_with_coprocessors(bad_map, network_ref=None)))

        # Missing required fields.
        for path in (("target",), ("roles",), ("transport",), ("firmware",),
                     ("transport", "bus"), ("firmware", "stack"), ("firmware", "provisioning")):
            with self.subTest(missing=path):
                board = self._board_with_coprocessors()
                node = board["coprocessors"]["c6"]
                for key in path[:-1]:
                    node = node[key]
                del node[path[-1]]
                self.assertFalse(self.validator.is_valid(board))

        # esp-hosted restricts target to official Espressif enum and requires protocol_version.
        for bad_target in ("wifi190", "ec800m", "esp32p4", "bk7258", "esp32h2", "ESP32C6", "esp32c6\n"):
            with self.subTest(hosted_bad_target=bad_target):
                board = self._board_with_coprocessors({"c6": self._c6_coprocessor(target=bad_target)})
                self.assertFalse(self.validator.is_valid(board))

        missing_ver = self._board_with_coprocessors()
        del missing_ver["coprocessors"]["c6"]["firmware"]["protocol_version"]
        self.assertFalse(self.validator.is_valid(missing_ver))

        # Invalid field values across coprocessor, transport, and firmware.
        for section, field, values in (
            ((), "target", ["", "EC800M", "ec_800m", "-ec800m", "ec800m-", "ec--800m", "ec800m\n", 123]),
            ((), "module", ["", "   ", 123, True]),
            ((), "flash_bytes", [0, -1, True, "4194304"]),
            ((), "roles", [[], ["wifi", "wifi"], ["ethernet"], ["wifi", 1], "wifi"]),
            (("transport",), "bus", ["i2c", "i2s", "sdio\n", True]),
            (("transport",), "mode", ["bulk", "raw", 1]),
            (("transport",), "clock_khz", [0, -40000, True, "40000"]),
            (("transport",), "bus_width", [0, 2, 8, True, "4"]),
            (("firmware",), "stack", ["lwip", "hosted", 1]),
            (("firmware",), "protocol_version", ["2.13", "v2.13.1", "2.13.1\n", "2.13.1-rc1", False]),
            (("firmware",), "app_project", ["", "  ", True]),
            (("firmware",), "provisioning", ["usb-dfu", "jtag", False]),
        ):
            for value in values:
                with self.subTest(section=section, field=field, value=value):
                    # Use at-modem for target slug tests so we exercise the general slug pattern.
                    if field == "target":
                        co = {
                            "target": "ec800m",
                            "roles": ["cellular"],
                            "transport": {"bus": "uart"},
                            "firmware": {"stack": "at-modem", "provisioning": "manual"},
                        }
                        board = self._board_with_coprocessors({"lte": co}, network_ref=None)
                        node = board["coprocessors"]["lte"]
                    else:
                        board = self._board_with_coprocessors()
                        node = board["coprocessors"]["c6"]
                    for key in section:
                        node = node[key]
                    node[field] = value
                    self.assertFalse(self.validator.is_valid(board))

        # Unknown extra fields rejected by additionalProperties: false at every level.
        for section in ((), ("transport",), ("firmware",)):
            with self.subTest(extra_section=section):
                board = self._board_with_coprocessors()
                node = board["coprocessors"]["c6"]
                for key in section:
                    node = node[key]
                node["unexpected_field"] = True
                self.assertFalse(self.validator.is_valid(board))

    def test_coprocessors_cross_constraints(self):
        # Mutual exclusion: top-level coprocessors forbids deprecated wiring.buses.sdio.slave_version.
        both = self._board_with_coprocessors()
        both["wiring"]["buses"]["sdio"]["slave_version"] = "2.13.1"
        self.assertFalse(self.validator.is_valid(both))

        # Legacy board without coprocessors may still declare sdio.slave_version.
        self.validator.validate(self.board)

        # factory-updater requires wiring.p4.partition_layout == "factory-dual-ota" when wiring.p4 exists.
        legacy_layout = self._board_with_coprocessors()
        legacy_layout["wiring"]["p4"]["partition_layout"] = "legacy-dual-ota"
        self.assertFalse(self.validator.is_valid(legacy_layout))

        missing_layout = self._board_with_coprocessors()
        del missing_layout["wiring"]["p4"]["partition_layout"]
        self.assertFalse(self.validator.is_valid(missing_layout))

        # Multi-module: even if only a secondary module uses factory-updater, legacy layout is rejected.
        c6_manual = self._c6_coprocessor()
        c6_manual["firmware"]["provisioning"] = "manual"
        lte_updater = {
            "target": "ec800m",
            "roles": ["cellular"],
            "transport": {"bus": "uart"},
            "firmware": {"stack": "at-modem", "provisioning": "factory-updater"},
        }
        multi_bad = self._board_with_coprocessors({"c6": c6_manual, "lte": lte_updater})
        multi_bad["wiring"]["p4"]["partition_layout"] = "legacy-dual-ota"
        self.assertFalse(self.validator.is_valid(multi_bad))
        multi_bad["wiring"]["p4"]["partition_layout"] = "factory-dual-ota"
        self.validator.validate(multi_bad)

        # Non-factory-updater provisioning works with legacy-dual-ota or omitted partition_layout.
        for prov in ("manual", "partition-ota", "http-ota"):
            with self.subTest(provisioning=prov):
                co = self._c6_coprocessor()
                co["firmware"]["provisioning"] = prov
                ok = self._board_with_coprocessors({"c6": co})
                ok["wiring"]["p4"]["partition_layout"] = "legacy-dual-ota"
                self.validator.validate(ok)

        # Physical bus existence: when wiring is present and any coprocessor uses SDIO, wiring.buses.sdio is required.
        wifi_host = copy.deepcopy(self.board)
        wifi_host["target"] = "esp32s3"
        wifi_host["tier"] = "T2"
        wifi_host["capabilities"] = ["audio", "buttons", "display", "wifi"]
        wifi_host["peripherals"] = {
            "display": {"presence": "required", "kind": "color-lcd", "part": "ST7789", "width": 320, "height": 240},
            "microphone": {"presence": "required", "part": "ES8311"},
            "speaker": {"presence": "required", "part": "ES8311"},
            "buttons": {"presence": "required", "count": 1},
        }
        wifi_host["keys"] = [{"name": "main", "role": "user", "software_readable": True}]
        wifi_host["wiring"] = {
            "buses": {
                "i2c": {"port": 0, "sda_pin": 1, "scl_pin": 2, "hz": 400000, "pullup": True},
                "i2s": {"i2s_port": 0, "mclk_pin": 3, "bclk_pin": 4, "ws_pin": 5, "din_pin": 6, "dout_pin": 7},
                "spi": {"spi_host": 1, "sclk_pin": 12, "mosi_pin": 11, "hz": 40000000},
                "sdio": {"clk_pin": 18, "cmd_pin": 19, "data_pins": [14, 15, 16, 17], "reset_pin": 21},
            },
            "devices": {
                "display": {"driver": "st7789", "cs_pin": 10, "dc_pin": 9, "reset_pin": 8,
                            "backlight_pin": -1, "transfer_pixels": 3200},
                "audio": {"driver": "es8311", "amp_pin": 20, "mic_gain_db": 24},
                "network": {"driver": "wifi"},
                "buttons": {"driver": "button_gpio", "pin": 0, "active_low": True, "pullup": True},
            },
        }
        wifi_host["coprocessors"] = {"c6": self._c6_coprocessor()}
        self.validator.validate(wifi_host)
        del wifi_host["wiring"]["buses"]["sdio"]
        self.assertFalse(self.validator.is_valid(wifi_host))
        wifi_host["coprocessors"] = {
            "lte": {
                "target": "ec800m",
                "roles": ["cellular"],
                "transport": {"bus": "uart"},
                "firmware": {"stack": "at-modem", "provisioning": "manual"},
            }
        }
        self.validator.validate(wifi_host)

    def test_network_coprocessor_reference(self):
        # Valid keys on hosted network device.
        for key in ("c6", "c6_main", "wifi-0"):
            with self.subTest(valid_ref=key):
                board = self._board_with_coprocessors({key: self._c6_coprocessor()}, network_ref=key)
                self.validator.validate(board)

        # Optional: hosted network may omit coprocessor reference.
        self.validator.validate(self._board_with_coprocessors(network_ref=None))

        # Invalid key names on hosted network device are rejected.
        for bad_ref in ("", "C6", "1c6", "_c6", "-c6", "c6.0", "c6\n", True, 123):
            with self.subTest(bad_ref=bad_ref):
                board = self._board_with_coprocessors(network_ref=bad_ref)
                self.assertFalse(self.validator.is_valid(board))

        # Declaring network.coprocessor without top-level coprocessors is rejected.
        orphan_ref = copy.deepcopy(self.board)
        orphan_ref["wiring"]["devices"]["network"]["coprocessor"] = "c6"
        self.assertFalse(self.validator.is_valid(orphan_ref))

        # Unknown fields on hosted network device remain rejected.
        extra_hosted = self._board_with_coprocessors()
        extra_hosted["wiring"]["devices"]["network"]["unknown_field"] = True
        self.assertFalse(self.validator.is_valid(extra_hosted))

        # Non-hosted network device (wifi) rejects coprocessor reference.
        wifi_ref = read(HERE.parent / "xmini/c3-v3/board.json")
        wifi_ref["coprocessors"] = {
            "lte": {
                "target": "ec800m",
                "roles": ["cellular"],
                "transport": {"bus": "uart"},
                "firmware": {"stack": "at-modem", "provisioning": "manual"},
            }
        }
        self.validator.validate(wifi_ref)
        wifi_ref["wiring"]["devices"]["network"]["coprocessor"] = "lte"
        self.assertFalse(self.validator.is_valid(wifi_ref))


if __name__ == "__main__":
    unittest.main()
