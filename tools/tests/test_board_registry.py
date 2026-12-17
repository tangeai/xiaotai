import json
import re
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from firmware.board_registry import ManifestError, build_command, load_boards  # noqa: E402


class BoardRegistryTest(unittest.TestCase):
    def test_s3_with_display_defaults_to_shared_lua_aquarium(self):
        root = Path(__file__).resolve().parents[2]
        required = {
            "CONFIG_STARTER_AQUARIUM=y",
            "CONFIG_STARTER_LUA_APP=y",
            "CONFIG_STARTER_DUAL_SCRIPT_APP=y",
            "CONFIG_STARTER_SCRIPT_CHECKPOINT_AQUARIUM=y",
            "CONFIG_STARTER_SCRIPT_SCENE_AQUARIUM=y",
            "CONFIG_STARTER_AQUARIUM_LUA_ONLY=y",
        }
        for board in load_boards(root):
            # 2.x S3 projects only; the 3.0 board tables (schema 2) carry no starter settings or board_config.h.
            if board.data["target"] != "esp32s3" or board.data["schema_version"] != 1:
                continue
            with self.subTest(board=board.id):
                defaults = set((board.project_path(root) / "sdkconfig.defaults").read_text(encoding="utf-8").splitlines())
                if "display" in board.data["capabilities"]:
                    self.assertFalse(required - defaults)
                    self.assertNotIn("CONFIG_STARTER_SCRIPT_MICROPYTHON=y", defaults)
                else:
                    self.assertNotIn("CONFIG_STARTER_AQUARIUM_LUA_ONLY=y", defaults)

    def test_registered_models_match_catalog(self):
        catalog = {"lckfb-bk7258": "lckfb-bk7258", "mgkfb-bk7258": "mgkfb-bk7258",
                   "lckfb-esp32s3": "lckfb-esp32s3",
                   "m5stack-cores3-lite": "m5stack-esp32s3-cores3-lite",
                   "waveshare-esp32p4-touch-lcd-43c-v10": "waveshare-p4-4.3"}
        root = Path(__file__).resolve().parents[2]
        for board in load_boards(root):
            project = root / board.project_dir
            cmake = project / ("ap/CMakeLists.txt" if board.data["platform"] == "beken"
                               else "components/starter_runtime/CMakeLists.txt")
            if board.id in catalog:
                self.assertIn(f'set(XIAOTAI_BOARD_MODEL "{catalog.pop(board.id)}")',
                              cmake.read_text(encoding="utf-8"))
        self.assertFalse(catalog)

    def test_stock_s3_spec_matches_board_driver_configuration(self):
        root = Path(__file__).resolve().parents[2]
        for board in load_boards(root):
            # 2.x S3 projects only; the 3.0 board tables (schema 2) carry no starter settings or board_config.h.
            if board.data["target"] != "esp32s3" or board.data["schema_version"] != 1:
                continue
            with self.subTest(board=board.id):
                variant, = board.data["variants"]
                spec = variant["peripherals"]
                config = (board.manifest_path.parent / "board_config.h").read_text(encoding="utf-8")
                values = dict(re.findall(r"^#define (\w+) ([^\s]+)", config, re.M))
                for peripheral, macro in (("display", "BOARD_HAS_COLOR_LCD"),
                                          ("touch", "BOARD_HAS_TOUCH"),
                                          ("camera", "BOARD_HAS_CAMERA")):
                    self.assertEqual(values[macro], str(int(spec[peripheral]["presence"] != "absent")))
                for field, macro in (("width", "LCD_H_RES"), ("height", "LCD_V_RES"),
                                     ("color_bits", "LCD_COLOR_BITS")):
                    self.assertEqual(spec["display"][field], int(values[macro]))
                self.assertEqual(values["BOARD_CAMERA_FRAME_SIZE"], "FRAMESIZE_QVGA")
                self.assertEqual((spec["camera"]["width"], spec["camera"]["height"]), (320, 240))
                for peripheral in ("microphone", "speaker"):
                    self.assertEqual(spec[peripheral]["sample_rate_hz"],
                                     int(values["AUDIO_HW_SAMPLE_RATE_HZ"].rstrip("U")))

    def test_layout_registry_matches_manifest_schema(self):
        root = Path(__file__).resolve().parents[2]
        profiles = json.loads((root / "product/interaction/profiles.json").read_text(encoding="utf-8"))
        schema = json.loads((root / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        variant = schema["properties"]["variants"]["items"]["properties"]
        self.assertEqual(set(profiles["layouts"]), set(variant["layout_profile"]["enum"]))

    def test_layout_requires_matching_font_size(self):
        for size in (None, 24, True, '16'):
            with self.subTest(size=size):
                root = self.make_root()
                self.write_manifest(root, self.manifest())
                path = root / 'product/interaction/profiles.json'
                data = json.loads(path.read_text(encoding="utf-8"))
                data['layouts']['none']['font_size_px'] = 0
                if size is not None:
                    data['layouts']['compact']['font_size_px'] = size
                else:
                    data['layouts']['compact'].pop('font_size_px', None)
                path.write_text(json.dumps(data))
                with self.assertRaisesRegex(ManifestError, 'font_size_px'):
                    load_boards(root)

    def make_root(self) -> Path:
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        root = Path(temp.name).resolve()
        (root / "product" / "interaction").mkdir(parents=True)
        (root / "product" / "interaction" / "profiles.json").write_text(
            json.dumps(
                {
                    "schema_version": 1,
                    "profiles": {
                        "headless-key": {"required_capabilities": []},
                        "touch-full": {"required_capabilities": ["display", "touch"]},
                    },
                    "layouts": {
                        "none": {"required_capabilities": [], "font_size_px": 0},
                        "compact": {"required_capabilities": ["display"], "font_size_px": 16},
                    },
                }
            ),
            encoding="utf-8",
        )
        (root / "project" / "tools").mkdir(parents=True)
        (root / "project" / "CMakeLists.txt").write_text("# test\n", encoding="utf-8")
        (root / "project" / "tools" / "build.sh").write_text("#!/bin/sh\n", encoding="utf-8")
        (root / "boards" / "vendor" / "model").mkdir(parents=True)
        (root / "boards" / "vendor" / "model" / "README.md").write_text(
            "# Test board\n", encoding="utf-8"
        )
        return root

    def manifest(self, **updates):
        data = {
            "schema_version": 1,
            "id": "vendor-model",
            "vendor": "Vendor",
            "model": "Model",
            "revision": None,
            "platform": "esp-idf",
            "target": "esp32s3",
            "sdk": {"name": "ESP-IDF", "version": "5.5.4"},
            "project_dir": "project",
            "capabilities": ["audio"],
            "resources": {"flash_bytes": None, "psram_bytes": None},
            "variants": [
                {
                    "name": "default",
                    "default": True,
                    "interaction_profile": "headless-key",
                    "layout_profile": "none",
                }
            ],
            "migration": {"stage": "legacy-project"},
        }
        data.update(updates)
        return data

    def write_manifest(self, root: Path, data) -> None:
        path = root / "boards" / "vendor" / "model" / "board.json"
        path.write_text(json.dumps(data), encoding="utf-8")

    def test_variant_peripherals_declare_display_and_camera_independently(self):
        root = self.make_root()
        data = self.manifest()
        data["variants"][0]["peripherals"] = {
            "display": {"presence": "optional", "kind": "text-oled",
                        "width": 128, "height": 32, "color_bits": 1},
            "camera": {"presence": "absent"},
        }
        self.write_manifest(root, data)
        board, = load_boards(root)
        self.assertEqual(board.data["variants"][0]["peripherals"]["camera"],
                         {"presence": "absent"})
        data["variants"][0]["peripherals"]["display"].pop("height")
        self.write_manifest(root, data)
        with self.assertRaisesRegex(ManifestError, "width and height"):
            load_boards(root)

    def test_loads_valid_manifest_and_selects_esp_idf(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest())
        board = load_boards(root)[0]
        command, cwd = build_command(root, board, "default")
        self.assertEqual(command, ["idf.py", "build"])
        self.assertEqual(cwd, root / "project")

    def test_selects_beken_build_adapter(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest(platform="beken", target="bk7258"))
        board = load_boards(root)[0]
        command, _ = build_command(root, board, "default")
        self.assertEqual(command, ["bash", "tools/build.sh"])

    def test_rejects_cross_platform_target(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest(platform="beken", target="esp32s3"))
        with self.assertRaisesRegex(ManifestError, "does not belong"):
            load_boards(root)

    def test_rejects_project_path_escape(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest(project_dir="../outside"))
        with self.assertRaisesRegex(ManifestError, "escapes the repository"):
            load_boards(root)

    def test_rejects_multiple_default_variants(self):
        root = self.make_root()
        self.write_manifest(
            root,
            self.manifest(
                variants=[
                    {
                        "name": "one",
                        "default": True,
                        "interaction_profile": "headless-key",
                        "layout_profile": "none",
                    },
                    {
                        "name": "two",
                        "default": True,
                        "interaction_profile": "headless-key",
                        "layout_profile": "none",
                    },
                ]
            ),
        )
        with self.assertRaisesRegex(ManifestError, "exactly one variant"):
            load_boards(root)

    def test_rejects_interaction_profile_without_hardware_capability(self):
        root = self.make_root()
        self.write_manifest(
            root,
            self.manifest(
                variants=[
                    {
                        "name": "default",
                        "default": True,
                        "interaction_profile": "touch-full",
                        "layout_profile": "compact",
                    }
                ]
            ),
        )
        with self.assertRaisesRegex(ManifestError, "requires capabilities"):
            load_boards(root)

    def test_rejects_headless_interaction_with_display_layout(self):
        root = self.make_root()
        self.write_manifest(
            root,
            self.manifest(
                capabilities=["audio", "display"],
                variants=[
                    {
                        "name": "default",
                        "default": True,
                        "interaction_profile": "headless-key",
                        "layout_profile": "compact",
                    }
                ],
            ),
        )
        with self.assertRaisesRegex(ManifestError, "requires the none layout"):
            load_boards(root)

    def test_rejects_display_interaction_without_display_layout(self):
        root = self.make_root()
        self.write_manifest(
            root,
            self.manifest(
                capabilities=["audio", "display", "touch"],
                variants=[
                    {
                        "name": "default",
                        "default": True,
                        "interaction_profile": "touch-full",
                        "layout_profile": "none",
                    }
                ],
            ),
        )
        with self.assertRaisesRegex(ManifestError, "requires a display layout"):
            load_boards(root)

    def test_rejects_unknown_build_variant(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest())
        board = load_boards(root)[0]
        with self.assertRaisesRegex(ManifestError, "unknown variant"):
            build_command(root, board, "missing")


class BoardSchemaTwoTest(unittest.TestCase):
    """Schema 2 adds tier and board-level peripherals; interaction and layout move to product.json."""

    make_root = BoardRegistryTest.make_root
    manifest = BoardRegistryTest.manifest
    write_manifest = BoardRegistryTest.write_manifest

    def manifest2(self, **updates):
        data = self.manifest(
            schema_version=2,
            tier="T2",
            capabilities=["audio", "buttons"],
            peripherals={
                "microphone": {"presence": "required", "part": "ES7210", "sample_rate_hz": 16000},
                "speaker": {"presence": "required", "part": "ES8311", "sample_rate_hz": 16000},
                "buttons": {"presence": "required", "count": 1},
                "display": {"presence": "absent"},
            },
            variants=[{"name": "default", "default": True}],
        )
        data.update(updates)
        return data

    def assertRejected(self, data, message):
        root = self.make_root()
        self.write_manifest(root, data)
        with self.assertRaisesRegex(ManifestError, message):
            load_boards(root)

    def test_schema2_manifest_loads_and_builds(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest2())
        board, = load_boards(root)
        self.assertEqual(board.data["tier"], "T2")
        self.assertEqual(build_command(root, board, "default")[0], ["idf.py", "build"])

    def test_schema2_t3_requires_h264(self):
        camera = {"presence": "required", "codec": "h264", "width": 1280, "height": 960}
        data = self.manifest2(tier="T3")
        self.assertRejected(data, "T3 requires the camera-h264")
        root = self.make_root()
        data["capabilities"] = ["audio", "buttons", "camera-h264"]
        data["peripherals"]["camera"] = camera
        self.write_manifest(root, data)
        board, = load_boards(root)
        self.assertEqual(board.data["tier"], "T3")

    def test_bring_up_board_stays_out_of_releases(self):
        from firmware.download_index import filenames
        root = self.make_root()
        self.write_manifest(root, self.manifest2(status="bring-up"))
        board, = load_boards(root)
        self.assertFalse(board.released)
        self.assertEqual(build_command(root, board, "default")[0], ["idf.py", "build"])
        self.assertEqual(filenames("v1.0.0", [board]), {})
        self.write_manifest(root, self.manifest2())
        board, = load_boards(root)
        self.assertTrue(board.released)
        self.assertTrue(filenames("v1.0.0", [board]))
        self.assertRejected(self.manifest2(status="beta"), "status must be released or bring-up")

    def test_schema2_rejects_invalid_tier(self):
        self.assertRejected(self.manifest2(tier="T4"), "tier must be T1, T2, or T3")

    def test_schema2_rejects_capability_without_peripheral(self):
        data = self.manifest2()
        del data["peripherals"]["speaker"]
        self.assertRejected(data, "capability audio requires peripherals: speaker")

    def test_schema2_rejects_peripheral_without_capability(self):
        data = self.manifest2()
        data["peripherals"]["camera"] = {"presence": "optional"}
        self.assertRejected(data, "peripherals.camera is declared without a matching capability")
        data["peripherals"]["camera"] = {"presence": "optional", "codec": "mjpeg"}
        self.assertRejected(data, "codec disagrees with board capabilities")

    def test_schema2_rejects_product_choices_in_variants(self):
        data = self.manifest2(variants=[{"name": "default", "default": True,
                                         "interaction_profile": "headless-key"}])
        self.assertRejected(data, "belong in product.json")

    def test_schema2_rejects_product_fields(self):
        self.assertRejected(self.manifest2(applications=["doorbell"]), "unknown fields: applications")

    def test_schema2_requires_tier_and_peripherals(self):
        data = self.manifest2()
        del data["peripherals"]
        self.assertRejected(data, "missing fields: peripherals")

    def test_schema1_stays_strict(self):
        self.assertRejected(self.manifest(tier="T2"), "unknown fields: tier")
        self.assertRejected(self.manifest(schema_version=3), "schema_version must be 1 or 2")

    def test_schema_file_agrees_with_registry(self):
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed")
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        validator = jsonschema.Draft202012Validator(schema)
        for path in sorted((root / "boards").glob("*/*/board.json")):
            with self.subTest(board=path.parent.name):
                validator.validate(json.loads(path.read_text(encoding="utf-8")))
        validator.validate(self.manifest2())
        for bad in (self.manifest2(tier="T4"), self.manifest(tier="T2"),
                    self.manifest2(variants=[{"name": "default", "default": True,
                                              "layout_profile": "none"}])):
            with self.subTest(bad=bad.get("tier")):
                self.assertFalse(validator.is_valid(bad))


if __name__ == "__main__":
    unittest.main()
