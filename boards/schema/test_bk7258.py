# SPDX-License-Identifier: MIT
"""BK7258 v2 draft contract. No registered v2 project or vendor SDK is required."""
import copy
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
LCKFB = HERE / "fixtures/lckfb-bk7258-v3.json"
MGKFB = HERE / "fixtures/mgkfb-bk7258-v3.json"


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


class Bk7258Catalog(unittest.TestCase):
    def test_sdk_facts_match_both_drafts(self):
        chip = read(HERE / "chips.json")["sdk_managed"]["bk7258"]
        devices = read(HERE / "devices.json")["sdk_managed"]["bk7258"]
        lckfb = read(LCKFB)
        mgkfb = read(MGKFB)

        for board in (lckfb, mgkfb):
            self.assertEqual(chip["platform"], board["platform"])
            self.assertEqual(chip["model"], "BK7258")
            self.assertEqual(chip["arch"], "cortex-m33-smp")
            self.assertEqual(chip["sdk"], board["sdk"]["name"])
            managed = board["sdk_managed"]
            self.assertEqual(managed["audio"]["input"], devices["audio"]["input"])
            self.assertEqual(managed["audio"]["output"], devices["audio"]["output"])
            self.assertIn(managed["audio"]["amp"]["kind"], devices["audio"]["amp_kinds"])
            self.assertEqual(managed["network"], devices["network"])
            self.assertIn(managed["display"]["driver"], devices["displays"])
            self.assertEqual(managed["camera"]["driver"], devices["cameras"]["driver"])
            self.assertTrue(set(managed["camera"]["sensors"]) <= set(devices["cameras"]["sensors"]))
            dvp = chip["fixed_dvp_pins"]
            self.assertEqual(managed["camera"]["mclk_pin"], dvp["mclk"])
            self.assertEqual(managed["camera"]["pclk_pin"], dvp["pclk"])
            self.assertEqual(managed["camera"]["hsync_pin"], dvp["hsync"])
            self.assertEqual(managed["camera"]["vsync_pin"], dvp["vsync"])
            self.assertEqual(managed["camera"]["data_pins"], dvp["data"])
            self.assertEqual(len(managed["buttons"]), board["peripherals"]["buttons"]["count"])
            for btn in managed["buttons"]:
                self.assertIn(btn["role"], devices["button_roles"])

        # LCKFB shares SIM_I2C1 (GPIO42/43) between FT6336 touch and camera SCCB.
        sim1 = chip["sim_i2c_buses"]["sim_i2c1"]
        self.assertIn(lckfb["sdk_managed"]["touch"]["driver"], devices["touch"])
        self.assertEqual(lckfb["sdk_managed"]["touch"]["scl_pin"], sim1["scl"])
        self.assertEqual(lckfb["sdk_managed"]["touch"]["sda_pin"], sim1["sda"])
        self.assertTrue(lckfb["sdk_managed"]["touch"]["shared_with_camera_sccb"])
        self.assertEqual(lckfb["sdk_managed"]["camera"]["sccb_scl_pin"], sim1["scl"])
        self.assertEqual(lckfb["sdk_managed"]["camera"]["sccb_sda_pin"], sim1["sda"])

        # MGKFB keeps unverified PSRAM and AEC reference null, has no touch, 3 buttons,
        # and reports logical 320x160 (count=2) in peripherals.display with 160x160 eyes in sdk_managed.
        self.assertIsNone(mgkfb["resources"]["psram_bytes"])
        self.assertIsNone(mgkfb["sdk_managed"]["audio"]["aec_reference"])
        self.assertNotIn("touch", mgkfb["capabilities"])
        self.assertNotIn("touch", mgkfb["sdk_managed"])
        self.assertEqual(mgkfb["peripherals"]["touch"], {"presence": "absent"})
        self.assertEqual(
            (mgkfb["peripherals"]["display"]["width"],
             mgkfb["peripherals"]["display"]["height"],
             mgkfb["peripherals"]["display"]["count"]),
            (320, 160, 2),
        )
        self.assertEqual(
            (mgkfb["sdk_managed"]["display"]["panel_width"],
             mgkfb["sdk_managed"]["display"]["panel_height"]),
            (160, 160),
        )
        self.assertEqual(
            [b["role"] for b in mgkfb["sdk_managed"]["buttons"]],
            ["main", "volume_up", "volume_down"],
        )


class Bk7258Schema(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            raise unittest.SkipTest("strict board validation requires jsonschema >= 4.10")
        schema = read(HERE / "board.schema.json")
        Draft202012Validator.check_schema(schema)
        cls.validator = Draft202012Validator(schema)
        cls.lckfb = read(LCKFB)
        cls.mgkfb = read(MGKFB)

    def run_validate_only(self, board):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "draft.json"
            path.write_text(json.dumps(board), encoding="utf-8")
            result = subprocess.run(
                [sys.executable, "tools/build.py", "--validate-only", str(path), "--format", "json"],
                cwd=ROOT, text=True, capture_output=True,
            )
            return result.returncode, json.loads(result.stdout), result.stderr

    def test_validate_only_both_fixtures_and_rejections(self):
        for name, fixture in (("lckfb", self.lckfb), ("mgkfb", self.mgkfb)):
            with self.subTest(fixture=name):
                code, errors, stderr = self.run_validate_only(fixture)
                self.assertEqual(code, 0, stderr + json.dumps(errors))
                self.assertEqual(errors, [])

        # Out-of-range GPIO pin must fail with exact JSON Pointer path.
        bad_pin = copy.deepcopy(self.lckfb)
        bad_pin["sdk_managed"]["buttons"][0]["pin"] = 56
        code, errors, _ = self.run_validate_only(bad_pin)
        self.assertEqual(code, 2)
        self.assertIn("/sdk_managed/buttons/0/pin", [e["path"] for e in errors])

        # Shared I2C 42/43 touch + camera cannot deny shared_with_camera_sccb.
        bad_i2c = copy.deepcopy(self.lckfb)
        bad_i2c["sdk_managed"]["touch"]["shared_with_camera_sccb"] = False
        code, errors, _ = self.run_validate_only(bad_i2c)
        self.assertEqual(code, 2)
        self.assertIn("/sdk_managed/touch/shared_with_camera_sccb", [e["path"] for e in errors])

        # D1: MGKFB dual-eye logical canvas must be 320x160, not single-eye 160x160.
        bad_eye = copy.deepcopy(self.mgkfb)
        bad_eye["peripherals"]["display"]["width"] = 160
        code, errors, _ = self.run_validate_only(bad_eye)
        self.assertEqual(code, 2)
        self.assertIn("/peripherals/display/width", [e["path"] for e in errors])

    def test_optional_camera_rotation(self):
        board = copy.deepcopy(self.lckfb)
        camera = board["sdk_managed"]["camera"]
        camera.pop("rotation", None)
        self.validator.validate(board)
        for rotation in (0, 1, 2, 3):
            with self.subTest(rotation=rotation):
                camera["rotation"] = rotation
                self.validator.validate(board)
        for rotation in (-1, 4, "1", 1.5):
            with self.subTest(rotation=rotation):
                camera["rotation"] = rotation
                self.assertFalse(self.validator.is_valid(board))

    def test_screen_capability_is_independent_of_touch_and_content(self):
        for fixture in (self.lckfb, self.mgkfb):
            board = copy.deepcopy(fixture)
            display = board["peripherals"]["display"]
            for capable in (False, True):
                display["full_ui_capable"] = capable
                self.validator.validate(board)
            display["full_ui_capable"] = 1
            self.assertFalse(self.validator.is_valid(board))
            display.update(full_ui_capable=True, display_content="full")
            self.assertFalse(self.validator.is_valid(board))
        board = copy.deepcopy(self.lckfb)
        for count in (0, 1, 2, 65536, 65537):
            board["peripherals"]["display"]["count"] = count
            self.assertEqual(self.validator.is_valid(board), 1 <= count <= 65536)

    def test_standard_keys_are_separate_from_wiring_roles(self):
        boot = {"name": "boot", "role": "system", "software_readable": True, "as": "main"}
        reset = {"name": "reset", "role": "system", "software_readable": False}
        main = {"name": "main", "role": "user", "software_readable": True}
        for keys in ([], [boot, reset], [dict(boot, name="power")], [main]):
            self.validator.validate(dict(self.lckfb, keys=keys))
        for name in ("vol_up", "vol_down", "ptt", "call", "aux1", "aux2"):
            self.validator.validate(dict(self.lckfb, keys=[dict(main, name=name)]))
        for keys in ([dict(boot, software_readable=False)], [{**reset, "as": "main"}],
                     [dict(reset, software_readable=True)], [dict(main, role="system")],
                     [dict(main, name="volume_up")], [main, main], [boot, main],
                     [boot, dict(boot, name="power")], [{**boot, "as": "call"}], [{**main, "as": "main"}]):
            with self.subTest(keys=keys):
                self.assertFalse(self.validator.is_valid(dict(self.mgkfb, keys=keys)))
        for name in ("power", "boot"):
            key = dict(reset, name=name)
            keys = [key, dict(key, software_readable=True)]
            self.assertFalse(self.validator.is_valid(dict(self.mgkfb, keys=keys)))

    def test_readable_keys_require_buttons_capability_and_peripheral(self):
        board = read(ROOT / "boards/xmini/c3-v3/board.json")
        del board["wiring"]["devices"]["buttons"]
        main = {"name": "main", "role": "user", "software_readable": True}
        power = {"name": "power", "role": "system", "software_readable": False}
        reset = dict(power, name="reset")
        boot = {**power, "name": "boot", "software_readable": True, "as": "main"}
        for capability, presence in ((False, "absent"), (False, "required"), (True, "absent"), (True, None)):
            case = copy.deepcopy(board)
            if not capability:
                case["capabilities"].remove("buttons")
            if presence is None:
                del case["peripherals"]["buttons"]
            else:
                case["peripherals"]["buttons"] = {"presence": presence}
            if not capability and presence == "absent":
                self.validator.validate(dict(case, keys=[power, reset]))
            for key in (main, boot, dict(power, software_readable=True)):
                with self.subTest(capability=capability, presence=presence, key=key):
                    self.assertFalse(self.validator.is_valid(dict(case, keys=[reset, key])))

    def test_single_button_counts_only_readable_keys(self):
        reset = {"name": "reset", "role": "system", "software_readable": False}
        main = {"name": "main", "role": "user", "software_readable": True}
        call = dict(main, name="call")
        for board in (self.lckfb, read(HERE / "fixtures/ace86s-br28.json")):
            with self.subTest(board=board["id"]):
                self.validator.validate(dict(board, keys=[reset, main]))
                self.assertFalse(self.validator.is_valid(dict(board, keys=[main, call])))
        self.validator.validate(dict(self.mgkfb, keys=[main, call, dict(main, name="ptt")]))

    def test_touchless_mgkfb_and_decoupled_touch(self):
        self.validator.validate(self.lckfb)
        self.validator.validate(self.mgkfb)

        # MGKFB without touch capability cannot carry sdk_managed.touch.
        bad = copy.deepcopy(self.mgkfb)
        bad["sdk_managed"]["touch"] = copy.deepcopy(self.lckfb["sdk_managed"]["touch"])
        self.assertFalse(self.validator.is_valid(bad))

        # Declaring touch capability without sdk_managed.touch is rejected.
        bad = copy.deepcopy(self.mgkfb)
        bad["capabilities"].append("touch")
        bad["peripherals"]["touch"] = {"presence": "required", "part": "FT6336"}
        self.assertFalse(self.validator.is_valid(bad))

        # Touch must stay decoupled from sdk_managed.display.
        bad = copy.deepcopy(self.lckfb)
        bad["sdk_managed"]["display"]["touch_address"] = 56
        self.assertFalse(self.validator.is_valid(bad))

        # LCKFB sharing GPIO42/43 between touch and camera requires shared_with_camera_sccb=true.
        bad = copy.deepcopy(self.lckfb)
        bad["sdk_managed"]["touch"]["shared_with_camera_sccb"] = False
        self.assertFalse(self.validator.is_valid(bad))

        # Separate I2C bus (e.g. SIM_I2C0 0/1) allows shared_with_camera_sccb=false.
        ok = copy.deepcopy(self.lckfb)
        ok["sdk_managed"]["touch"].update(i2c_bus="sim_i2c0", scl_pin=0, sda_pin=1, shared_with_camera_sccb=False)
        self.validator.validate(ok)

    def test_dual_eye_gc9d01_and_multi_button_roles(self):
        # D1: peripherals.display keeps logical 320x160 (count=2); peripherals.buttons stays generic.
        for pointer, value in (
            ("peripherals/display/width", 160),
            ("peripherals/display/height", 240),
            ("peripherals/display/count", 1),
            ("sdk_managed/display/logical_width", 160),
            ("sdk_managed/display/panel_width", 320),
            ("sdk_managed/display/left/bus", 2),
        ):
            with self.subTest(pointer=pointer, value=value):
                board = copy.deepcopy(self.mgkfb)
                *keys, field = pointer.split("/")
                node = board
                for key in keys:
                    node = node[key]
                node[field] = value
                self.assertFalse(self.validator.is_valid(board))

        # Generic peripherals.buttons must not grow a roles field (D1).
        bad = copy.deepcopy(self.mgkfb)
        bad["peripherals"]["buttons"]["roles"] = ["main", "volume_up", "volume_down"]
        self.assertFalse(self.validator.is_valid(bad))

        # Button array validation: unknown role, empty list, missing main, duplicate main.
        for buttons in (
            [],
            [{"role": "volume_up", "pin": 13, "active_low": True, "pullup": True}],
            [{"role": "main", "pin": 12, "active_low": True, "pullup": True},
             {"role": "main", "pin": 13, "active_low": True, "pullup": True}],
            [{"role": "main", "pin": 12, "active_low": True, "pullup": True},
             {"role": "power", "pin": 8, "active_low": True, "pullup": True}],
        ):
            with self.subTest(buttons=buttons):
                board = copy.deepcopy(self.mgkfb)
                board["sdk_managed"]["buttons"] = buttons
                self.assertFalse(self.validator.is_valid(board))

    def test_reject_incompatible_hardware_and_unknown_fields(self):
        for pointer, value in (
            ("target", "esp32s3"),
            ("target", "br28"),
            ("target", "bk7259"),
            ("platform", "esp-idf"),
            ("platform", "byle"),
            ("project_dir", "firmware/beken/bk7258/lckfb-bk7258-xiaotai"),
            ("sdk_managed/audio/aec_reference", "external"),
            ("sdk_managed/network/type", "ethernet"),
            ("sdk_managed/camera/sensors", ["OV5647"]),
            ("sdk_managed/camera/data_pins", [32, 33, 34]),
            ("variants", [{"name": "default", "default": True, "interaction_profile": "touch-full"}]),
        ):
            with self.subTest(pointer=pointer, value=value):
                board = copy.deepcopy(self.lckfb)
                *keys, field = pointer.split("/")
                node = board
                for key in keys:
                    node = node[key]
                node[field] = value
                self.assertFalse(self.validator.is_valid(board))

        # Closed additionalProperties on every sdk_managed section.
        for section in ("audio", "network", "display", "touch", "camera"):
            with self.subTest(section=section):
                board = copy.deepcopy(self.lckfb)
                board["sdk_managed"][section]["unknown_field"] = True
                self.assertFalse(self.validator.is_valid(board))

        bad_ind = copy.deepcopy(self.mgkfb)
        bad_ind["sdk_managed"]["indicators"]["blue_pin"] = 44
        self.assertFalse(self.validator.is_valid(bad_ind))

    def test_sdk_metadata_is_strict(self):
        for name in ("chips", "devices"):
            with self.subTest(name=name):
                data = read(HERE / (name + ".json"))
                validator = type(self.validator)(read(HERE / (name + ".schema.json")))
                validator.validate(data)
                data["sdk_managed"]["bk7258"]["typo"] = True
                self.assertFalse(validator.is_valid(data))

    def test_platform_isolation_and_legacy_v1_regression(self):
        # Missing sdk_managed on BK7258 v2 is rejected.
        board = copy.deepcopy(self.lckfb)
        del board["sdk_managed"]
        self.assertFalse(self.validator.is_valid(board))

        # Migrated LCKFB board manifest validates as v2 with sdk_managed and rejects wiring.
        lckfb_live = read(ROOT / "boards/lckfb/bk7258/board.json")
        self.assertEqual(lckfb_live["schema_version"], 2)
        self.assertEqual(lckfb_live["project_dir"], "firmware/beken/app")
        self.assertEqual(lckfb_live["sdk_managed"]["camera"]["rotation"], 1)
        self.assertEqual(self.lckfb["sdk_managed"]["camera"]["rotation"], 1)
        self.assertNotIn("rotation", self.mgkfb["sdk_managed"]["camera"])
        self.validator.validate(lckfb_live)
        bad_lckfb = copy.deepcopy(lckfb_live)
        del bad_lckfb["sdk_managed"]
        self.assertFalse(self.validator.is_valid(bad_lckfb))

        # Migrated MGKFB board manifest validates as v2 with sdk_managed, dual-eye display,
        # and explicit physical keys, and rejects missing sdk_managed or ESP wiring.
        mgkfb_live = read(ROOT / "boards/mgkfb/bk7258/board.json")
        self.assertEqual(mgkfb_live["schema_version"], 2)
        self.assertEqual(mgkfb_live["project_dir"], "firmware/beken/app")
        self.assertEqual(mgkfb_live["peripherals"]["display"]["count"], 2)
        self.assertEqual(mgkfb_live["peripherals"]["touch"], {"presence": "absent"})
        self.assertNotIn("touch", mgkfb_live["capabilities"])
        self.assertNotIn("touch", mgkfb_live["sdk_managed"])
        self.assertEqual(
            [k["name"] for k in mgkfb_live["keys"]],
            ["main", "vol_up", "vol_down", "reset"],
        )
        self.assertEqual(mgkfb_live["resources"]["psram_bytes"], 16777216)
        self.validator.validate(mgkfb_live)
        bad_mgkfb = copy.deepcopy(mgkfb_live)
        del bad_mgkfb["sdk_managed"]
        self.assertFalse(self.validator.is_valid(bad_mgkfb))

        # ESP-IDF rejects sdk_managed; BK7258 v2 rejects ESP wiring.
        esp = read(ROOT / "boards/xmini/c3-v3/board.json")
        self.validator.validate(esp)
        esp["sdk_managed"] = self.lckfb["sdk_managed"]
        self.assertFalse(self.validator.is_valid(esp))
        self.assertFalse(self.validator.is_valid(dict(self.lckfb, wiring=esp["wiring"])))

        # BR28 and BK7258 sdk_managed blocks cannot cross platforms.
        br28 = read(HERE / "fixtures/ace86s-br28.json")
        self.validator.validate(br28)
        self.assertFalse(self.validator.is_valid(dict(self.lckfb, sdk_managed=br28["sdk_managed"])))
        self.assertFalse(self.validator.is_valid(dict(br28, sdk_managed=self.lckfb["sdk_managed"])))


if __name__ == "__main__":
    unittest.main()
