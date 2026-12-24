# SPDX-License-Identifier: MIT
"""BR28 draft contract. No registered project or vendor SDK is required."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
DRAFT = HERE / "fixtures/ace86s-br28.json"


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


class Br28Catalog(unittest.TestCase):
    def test_sdk_facts_match_draft(self):
        board = read(DRAFT)
        chip = read(HERE / "chips.json")["sdk_managed"][board["target"]]
        devices = read(HERE / "devices.json")["sdk_managed"][board["target"]]
        self.assertEqual(chip["platform"], board["platform"])
        self.assertEqual(chip["model"], "JL701N")
        self.assertIn(board["sdk_managed"]["buttons"]["pin"], chip["documented_boot_pins"][board["id"]])
        self.assertEqual(devices, board["sdk_managed"])


class Br28Schema(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            raise unittest.SkipTest("strict board validation requires jsonschema >= 4.10")
        schema = read(HERE / "board.schema.json")
        Draft202012Validator.check_schema(schema)
        cls.validator = Draft202012Validator(schema)
        cls.board = read(DRAFT)

    def test_validate_only(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "draft.json"
            for pin, status in (("PB1", 0), ("PB2", 2)):
                board = copy.deepcopy(self.board)
                board["sdk_managed"]["buttons"]["pin"] = pin
                path.write_text(json.dumps(board), encoding="utf-8")
                result = subprocess.run(
                    [sys.executable, "tools/build.py", "--validate-only", str(path), "--format", "json"],
                    cwd=ROOT, text=True, capture_output=True,
                )
                self.assertEqual(result.returncode, status, result.stdout + result.stderr)
                errors = json.loads(result.stdout)
                if status:
                    self.assertIn("/sdk_managed/buttons/pin", [e["path"] for e in errors])
                else:
                    self.assertEqual(errors, [])

    def test_reject_incompatible_hardware(self):
        self.validator.validate(self.board)
        for pointer, value in (
            ("schema_version", 1), ("target", "esp32s3"), ("target", "bk7258"),
            ("platform", "esp-idf"), ("platform", "beken"),
            ("project_dir", "firmware/byle/br28/ace86s-xiaotai"),
            ("sdk_managed/audio/aec_reference", "external"),
            ("sdk_managed/network/bus", "spi"), ("sdk_managed/network/module", "BK7258"),
            ("sdk_managed/buttons/active_low", False), ("sdk_managed/buttons/pullup", False),
            ("peripherals/buttons/count", 2), ("peripherals/microphone/channels", 2),
            ("peripherals/speaker/presence", "absent"),
            ("capabilities", ["audio", "buttons"]),
            ("capabilities", ["audio", "aec", "buttons", "wifi", "display"]),
            ("variants", [{"name": "default", "default": True, "layout_profile": "none"}]),
        ):
            with self.subTest(pointer=pointer, value=value):
                board = copy.deepcopy(self.board)
                *keys, field = pointer.split("/")
                node = board
                for key in keys:
                    node = node[key]
                node[field] = value
                self.assertFalse(self.validator.is_valid(board))

    def test_sdk_metadata_is_strict(self):
        for name in ("chips", "devices"):
            with self.subTest(name=name):
                data = read(HERE / (name + ".json"))
                validator = type(self.validator)(read(HERE / (name + ".schema.json")))
                validator.validate(data)
                data["sdk_managed"]["br28"]["typo"] = True
                self.assertFalse(validator.is_valid(data))

    def test_closed_sdk_fields_and_platform_isolation(self):
        board = copy.deepcopy(self.board)
        del board["sdk_managed"]
        self.assertFalse(self.validator.is_valid(board))
        board = copy.deepcopy(self.board)
        del board["sdk_managed"]["network"]
        self.assertFalse(self.validator.is_valid(board))
        board["sdk_managed"]["network"] = self.board["sdk_managed"]["network"]
        board["sdk_managed"]["buttons"]["gesture"] = "double"
        self.assertFalse(self.validator.is_valid(board))
        esp = read(ROOT / "boards/xmini/c3-v3-v3/board.json")
        self.validator.validate(esp)
        esp["sdk_managed"] = self.board["sdk_managed"]
        self.assertFalse(self.validator.is_valid(esp))
        self.assertFalse(self.validator.is_valid(dict(self.board, wiring=esp["wiring"])))


if __name__ == "__main__":
    unittest.main()
