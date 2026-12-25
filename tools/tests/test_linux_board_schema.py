# SPDX-License-Identifier: MIT
"""Embedded Linux board schema. No platform build or device registration needed."""
import json
from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[2]
SCHEMA = ROOT / "boards/schema/board.schema.json"


def example():
    return {
        "schema_version": 2,
        "id": "example-evaluation-board",
        "vendor": "Example",
        "model": "Evaluation Board",
        "revision": None,
        "platform": "linux",
        "target": "example-soc",
        "sdk": {"name": "buildroot", "version": "2024.02.1"},
        "project_dir": "firmware/linux/app",
        "tier": "T3",
        "status": "bring-up",
        "capabilities": ["aec", "audio", "camera-h264", "display", "touch", "wifi"],
        "resources": {"flash_bytes": None, "psram_bytes": None,
                      "ddr_bytes": None, "emmc_bytes": 7818182656},
        "peripherals": {
            "display": {"presence": "required", "kind": "color-lcd", "part": "LCD",
                        "width": 480, "height": 320, "color_bits": 32, "full_ui_capable": True},
            "touch": {"presence": "required", "part": "touchscreen"},
            "camera": {"presence": "required", "part": "sensor", "codec": "h264", "width": 1280, "height": 720},
            "microphone": {"presence": "required", "part": "codec", "sample_rate_hz": 16000, "channels": 1},
            "speaker": {"presence": "required", "part": "codec", "sample_rate_hz": 16000, "channels": 2},
            "buttons": {"presence": "absent"},
        },
        "variants": [{"name": "default", "default": True}],
        "migration": {"stage": "board-adapter"},
    }


class LinuxSchema(unittest.TestCase):
    def test_embedded_project_is_distinct_from_the_desktop_sample(self):
        schema = json.loads(SCHEMA.read_bytes())
        self.assertIn("linux", schema["properties"]["platform"]["enum"])
        rules = [item["then"] for item in schema["allOf"]
                 if item.get("if", {}).get("properties", {}).get("platform") == {"const": "linux"}]
        self.assertEqual(len(rules), 1)
        self.assertEqual(rules[0]["properties"]["project_dir"], {"const": "firmware/linux/app"})


class StrictLinuxSchema(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            raise unittest.SkipTest("strict board validation requires jsonschema >= 4.10")
        schema = json.loads(SCHEMA.read_bytes())
        Draft202012Validator.check_schema(schema)
        cls.validator = Draft202012Validator(schema)

    def test_independent_hardware_and_release_status(self):
        board = example()
        self.validator.validate(board)
        board.update(status="released", target="other_soc",
                     sdk={"name": "example-buildroot", "version": "ab12" * 10})
        board["resources"].update(ddr_bytes=268435456, emmc_bytes=None)
        self.validator.validate(board)

    def test_network_route_requires_a_coprocessor(self):
        board = example()
        board["wiring"] = {"devices": {"network": {"driver": "hosted", "coprocessor": "radio"}}}
        self.assertFalse(self.validator.is_valid(board))
        board["coprocessors"] = {"radio": {
            "target": "example", "roles": ["wifi"], "transport": {"bus": "sdio"},
            "firmware": {"stack": "custom-rpc", "provisioning": "manual"},
        }}
        self.validator.validate(board)
        board["wiring"]["devices"]["network"]["gpio"] = 3
        self.assertFalse(self.validator.is_valid(board))

    def test_reject_mixed_and_unpinned_inputs(self):
        board = example()
        for field, choices in {
            "target": ("", "esp32p4", "bk7258", "br28", "linux", "soc\n", "soc\r\n", "../soc"),
            "platform": ("esp-idf", "beken", "byle"),
            "project_dir": ("firmware/linux", "firmware/linux/xiaotai-linux-sample"),
            "schema_version": (1,), "wiring": ({},), "sdk_managed": ({},),
            "sdk": tuple({"name": "buildroot", "version": v}
                         for v in ("latest", "HEAD", "main", "master", "1.0\n")),
            "resources": ({"flash_bytes": None, "psram_bytes": None},
                          *({**board["resources"], key: 0} for key in ("ddr_bytes", "emmc_bytes")),
                          {**board["resources"], "psram_bytes": 8388608}),
        }.items():
            for value in choices:
                with self.subTest(field=field, value=value):
                    self.assertFalse(self.validator.is_valid({**board, field: value}))

    def test_other_platforms_keep_their_resource_contract(self):
        for path in sorted((ROOT / "boards").glob("*/*/board.json")):
            original = json.loads(path.read_bytes())
            if original["platform"] == "linux":
                continue
            with self.subTest(board=original["id"]):
                self.validator.validate(original)
                for key in ("ddr_bytes", "emmc_bytes"):
                    resources = {**original["resources"], key: None}
                    self.assertFalse(self.validator.is_valid({**original, "resources": resources}))
                self.assertFalse(self.validator.is_valid({**original, "target": "other-soc"}))


if __name__ == "__main__":
    unittest.main()
