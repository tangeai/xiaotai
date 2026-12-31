import json
import re
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from firmware import board_registry as registry  # noqa: E402
from firmware.board_registry import ManifestError, build_command, load_boards  # noqa: E402
import generate_3_0_config as gen  # noqa: E402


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
        catalog = {"lckfb-esp32s3": "lckfb-esp32s3",
                   "m5stack-cores3-lite": "m5stack-esp32s3-cores3-lite"}
        root = Path(__file__).resolve().parents[2]
        v2_shared_seen = set()
        for board in load_boards(root):
            if board.id in ("lckfb-bk7258", "mgkfb-bk7258"):
                self.assertEqual(board.data["schema_version"], 2)
                self.assertEqual(board.project_dir, "firmware/beken/app")
                v2_shared_seen.add(board.id)
                continue
            if board.id in ("waveshare-esp32p4-touch-lcd-43c-v10", "waveshare-esp32-c6-touch-amoled-1-8-v2"):
                self.assertEqual(board.data["schema_version"], 2)
                self.assertEqual(board.project_dir, "firmware/esp-idf/app")
                v2_shared_seen.add(board.id)
                continue
            project = root / board.project_dir
            if board.id == "m5stack-cores3-lite":
                self.assertEqual(board.project_dir, "firmware/esp-idf/app")
                model = catalog.pop(board.id)
                self.assertEqual(board.data["profile_model"], model)
                files = gen.render(root, board.manifest_path, root / registry.COMPANION)
                self.assertIn(f'set(XIAOTAI_PROFILE_MODEL "{model}")', files[gen.CMAKE_NAME].decode())
                self.assertIn(f'.profile_model = "{model}"', files["xiaotai_board_gen.c"].decode())
                self.assertNotIn(board.id, registry.LEGACY_BOARDS)
                continue
            cmake = project / ("ap/CMakeLists.txt" if board.data["platform"] == "beken"
                               else "components/starter_runtime/CMakeLists.txt")
            if board.id in catalog:
                self.assertIn(f'set(XIAOTAI_BOARD_MODEL "{catalog.pop(board.id)}")',
                              cmake.read_text(encoding="utf-8"))
        self.assertEqual(v2_shared_seen,
                         {"lckfb-bk7258", "mgkfb-bk7258", "waveshare-esp32p4-touch-lcd-43c-v10",
                          "waveshare-esp32-c6-touch-amoled-1-8-v2"})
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
        for size in (None, 16, 24, 26, True, '18'):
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
                        "compact": {"required_capabilities": ["display"], "font_size_px": 18},
                        "large": {"required_capabilities": ["display"], "font_size_px": 26},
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


class Bk7258SharedBuildTest(unittest.TestCase):
    make_root = BoardRegistryTest.make_root

    def test_legacy_beken_projects_keep_their_native_commands(self):
        from firmware.firmware_version import read_board_version, read_build_number

        root = Path(__file__).resolve().parents[2]
        for board in load_boards(root):
            if board.data["platform"] != "beken" or board.data["schema_version"] != 1:
                continue
            with self.subTest(board=board.id):
                project = root / "firmware/beken/bk7258" / (board.id + "-xiaotai")
                self.assertEqual(build_command(root, board, board.default_variant()),
                                 (["bash", "tools/build.sh"], project))
                self.assertEqual(str(read_board_version(root, board.id)), "2.1.6")
                self.assertGreaterEqual(read_build_number(project), {"lckfb-bk7258": 127, "mgkfb-bk7258": 71}[board.id])

    def test_shared_build_selects_one_manifest_and_stages_before_native_dispatch(self):
        import build
        import shutil
        from unittest import mock

        repo = Path(__file__).resolve().parents[2]
        root = self.make_root()
        project = root / "firmware/beken/app"
        project.parent.mkdir(parents=True)
        (root / "project").rename(project)
        for relative in ("VERSION", "port/include/xiaotai/needs.h", "products/companion/product.json",
                         "products/doorbell/product.json",
                         "product/interaction/profiles.json"):
            (root / relative).parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(repo / relative, root / relative)
        for vendor in ("lckfb", "mgkfb"):
            data = json.loads((repo / f"boards/schema/fixtures/{vendor}-bk7258-v3.json").read_text())
            del data["evidence"]
            path = root / f"boards/{vendor}/bk7258/board.json"
            path.parent.mkdir(parents=True)
            path.write_text(json.dumps(data))

        boards = load_boards(root)
        self.assertEqual(len(boards), 2)
        outputs = set()
        for board in boards:
            command, cwd = build_command(root, board, "default")
            self.assertEqual(cwd, project)
            self.assertEqual(command[:2], ["bash", "tools/build.sh"])
            args = dict(zip(command[2::2], command[3::2]))
            self.assertEqual(Path(args["--board"]), board.manifest_path)
            self.assertEqual(Path(args["--product"]), root / "products/companion/product.json")
            self.assertEqual(args["--variant"], "default")
            generated = Path(args["--generated-dir"])
            outputs.update((generated, Path(args["--out"])))
            with mock.patch.object(build, "__file__", str(root / "tools/build.py")), \
                    mock.patch.object(sys, "argv", ["build.py", "--board", board.id, "--dry-run"]), \
                    mock.patch.object(build.subprocess, "run") as native, mock.patch("builtins.print"):
                self.assertEqual(build.main(), 0)
                native.assert_not_called()
                self.assertFalse(generated.exists())
                sys.argv.pop()
                native.return_value.returncode = 0
                self.assertEqual(build.main(), 0)
                self.assertEqual(native.call_args.args[0], command)
                self.assertIn(board.id, (generated / "xiaotai_board_gen.c").read_text())
                sys.argv.extend(["--product", "products/doorbell/product.json"])
                self.assertEqual(build.main(), 0)
                override = native.call_args.args[0]
                args = dict(zip(override[2::2], override[3::2]))
                self.assertEqual(Path(args["--product"]), root / "products/doorbell/product.json")
                other = Path(args["--generated-dir"])
                self.assertEqual(other, project / "build" / board.id / "doorbell/default/generated")
                self.assertEqual(Path(args["--out"]), other.parent / "out")
                for directory, name in ((generated, "companion"), (other, "doorbell")):
                    header = (directory / "xiaotai_product_config.h").read_text()
                    self.assertRegex(header, rf'XIAOTAI_PRODUCT_ID\s+"{name}"')
        self.assertEqual(len(outputs), 4)
        (project / "tools/build.sh").unlink()
        with self.assertRaisesRegex(ManifestError, "tools/build.sh"):
            load_boards(root)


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

    def legacy_storage(self, **parts):
        storage = {
            "identity": {"layout": "record", "space": "oldfw", "fingerprint": "lower-colon", "client_prefix": "mini"},
            "wifi": {"layout": "plain", "space": "oldfw"},
        }
        for part, changes in parts.items():
            storage[part] = {k: v for k, v in {**storage.get(part, {}), **changes}.items() if v is not None}
        return self.manifest2(migration={"stage": "board-adapter", "legacy_storage": storage})

    def test_legacy_storage_is_exact_in_registry_and_schema(self):
        """A wrong value here would hide the binding of every upgraded device."""
        good = [self.legacy_storage(), self.legacy_storage(identity={"fingerprint": "upper-colon"})]
        for part in ("identity", "wifi"):
            alone = self.legacy_storage()
            del alone["migration"]["legacy_storage"][part]
            good.append(alone)
        bad = {
            "layout is invalid": self.legacy_storage(identity={"layout": "strings"}),
            "space is invalid": self.legacy_storage(identity={"space": "sixteen_letters_"}),
            "fingerprint is invalid": self.legacy_storage(identity={"fingerprint": "lower"}),
            "client_prefix is invalid": self.legacy_storage(identity={"client_prefix": "C3 "}),
            "identity requires exactly": self.legacy_storage(identity={"client_prefix": None}),
            "wifi.space is invalid": self.legacy_storage(wifi={"space": "old-fw"}),
            "wifi requires exactly": self.legacy_storage(wifi={"password": "x"}),
            "supports only identity and wifi": self.legacy_storage(volume={"space": "oldfw"}),
            # A pattern ending in $ would let these through: Python's $ also matches before a final newline.
            "identity.space is invalid": self.legacy_storage(identity={"space": "oldfw\n"}),
            "identity.client_prefix is invalid": self.legacy_storage(identity={"client_prefix": "c3\n"}),
        }
        empty = self.manifest2(migration={"stage": "board-adapter", "legacy_storage": {}})
        for message, data in bad.items():
            with self.subTest(message=message):
                self.assertRejected(data, message)
        self.assertRejected(empty, "supports only identity and wifi")
        self.assertRejected(self.manifest(migration=good[0]["migration"]), "requires a schema 2 ESP-IDF board")
        for data in good:
            root = self.make_root()
            self.write_manifest(root, data)
            self.assertEqual(load_boards(root)[0].data["migration"], data["migration"])
        root = Path(__file__).resolve().parents[2]
        beken = next(b for b in load_boards(root) if b.data["platform"] == "beken" and b.data["schema_version"] == 2)
        managed = {**beken.data, "migration": good[0]["migration"]}
        with self.assertRaisesRegex(ManifestError, "requires a schema 2 ESP-IDF board"):
            registry.validate_manifest(root, beken.manifest_path, managed, registry.load_interaction_profiles(root),
                                       registry.load_layout_profiles(root))
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed")
        schema = json.loads((root / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        validator = jsonschema.Draft202012Validator(schema)
        for data in good:
            validator.validate(data)
        validator.validate(beken.data)
        for message, data in {**bad, "empty": empty, "beken": managed,
                              "schema 1": self.manifest(migration=good[0]["migration"])}.items():
            with self.subTest(schema=message):
                self.assertFalse(validator.is_valid(data))

    def test_names_ending_in_a_newline_are_rejected_by_registry_and_schema(self):
        variant = self.manifest()["variants"][0]
        cases = {
            "id": self.manifest(id=self.manifest()["id"] + "\n"),
            "name": self.manifest(variants=[{**variant, "name": variant["name"] + "\n"}]),
            "interaction_profile": self.manifest(
                variants=[{**variant, "interaction_profile": variant["interaction_profile"] + "\n"}]),
        }
        for field, data in cases.items():
            with self.subTest(registry=field):
                self.assertRejected(data, "")
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed")
        root = Path(__file__).resolve().parents[2]
        schema = json.loads((root / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        validator = jsonschema.Draft202012Validator(schema)
        validator.validate(self.manifest())
        for field, data in cases.items():
            with self.subTest(schema=field):
                self.assertFalse(validator.is_valid(data))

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


class BoardContractTest(unittest.TestCase):
    root = Path(__file__).resolve().parents[2]
    schema = root / "boards/schema"

    def setUp(self):
        self.board = json.loads((self.root / "boards/xmini/c3-v3/board.json").read_text())
        self.wiring = self.board["wiring"]

    def validator(self, name):
        try:
            from jsonschema import Draft202012Validator
        except ImportError:
            self.skipTest("strict contract tests require jsonschema >= 4.10")
        schema = json.loads((self.schema / (name + ".schema.json")).read_text())
        Draft202012Validator.check_schema(schema)
        return Draft202012Validator(schema)

    def test_catalog_matches_wiring_factories(self):
        from firmware import board_wiring

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        self.assertEqual(set(catalog), set.union(*board_wiring.DRIVERS.values()))
        definitions = json.loads((self.schema / "board.schema.json").read_text())["$defs"]
        for driver, entry in catalog.items():
            self.assertIn(driver, board_wiring.DRIVERS[entry["role"]])
            kind = "lcd" if driver in ("st7789", "st7796", "ili9342c") else driver
            required, optional = board_wiring.FIELDS[kind]
            fields = definitions[kind]
            self.assertEqual(set(fields["required"]), {"driver", *required.split()})
            self.assertEqual(set(fields["properties"]) - set(fields["required"]), set(optional.split()))
            self.assertEqual(set(entry["required_parameters"]) | set(entry["required_pins"]), set(required.split()))
            self.assertEqual(set(entry["optional_parameters"]), set(optional.split()))
            self.assertEqual(set(entry["required_pins"]),
                             {p for p in required.split() if p.endswith("_pin") or p in ("pin", "data_pins")})

    def test_chip_profiles_cover_wiring_targets(self):
        from firmware import board_wiring

        chips = json.loads((self.schema / "chips.json").read_text())["chips"]
        self.assertEqual(set(chips), set(board_wiring.GPIO))
        for name, chip in chips.items():
            self.assertTrue(board_wiring.GPIO[name] <= set(chip["gpio"]))
            for key in ("strapping", "flash", "psram", "adc", "octal_memory"):
                self.assertTrue(set(chip[key]) <= set(chip["gpio"]))
            self.assertTrue({"i2c", "spi", "i2s", "pwm"} <= set(chip["matrix"]))

    def test_metadata_schemas_reject_typos(self):
        for name in ("devices", "chips"):
            validator = self.validator(name)
            data = json.loads((self.schema / (name + ".json")).read_text())
            validator.validate(data)
            next(iter(data[name].values()))["typo"] = 42
            self.assertFalse(validator.is_valid(data))

    def test_video_decoder_catalog(self):
        data = json.loads((self.schema / "chips.json").read_text())
        decoders = data.get("video_decoders", {})
        self.assertEqual(decoders, {
            "esp-idf/esp32s31": ["mjpeg"],
            "esp-idf/esp32p4": ["mjpeg"],
            "linux/rv1106": ["mjpeg"],
        })
        registered = {f"{b.data['platform']}/{b.data['target']}" for b in load_boards(self.root)}
        self.assertFalse(set(decoders) - registered)

    def test_video_decoder_schema(self):
        validator = self.validator("chips")
        data = json.loads((self.schema / "chips.json").read_text())
        data.pop("video_decoders", None)
        validator.validate(data)
        key = "esp-idf/esp32s31"
        for codecs in ([], ["mjpeg"]):
            validator.validate(dict(data, video_decoders={key: codecs}))
        for invalid in ([], {"esp32s31": []}, {key + "\n": []}, {key + "/extra": []},
                        {key: "mjpeg"}, {key: ["h264"]}, {key: ["mjpeg", "mjpeg"]}):
            with self.subTest(invalid=invalid):
                self.assertFalse(validator.is_valid(dict(data, video_decoders=invalid)))

    def test_indexed_straps_are_exact(self):
        validator = self.validator("chips")
        data = json.loads((self.schema / "chips.json").read_text())
        chip = data["chips"]["esp32c6"]
        board_id = "fixture-c6"
        key = "/wiring/buses/qspi/data_pins/"
        straps = chip.setdefault("documented_straps", {})
        straps[board_id] = {key + "3": 4}
        for suffix in ("4", "03", "-1", "3/0", ""):
            straps[board_id][key + suffix] = 4
            self.assertFalse(validator.is_valid(data))
            del straps[board_id][key + suffix]
        validator.validate(data)
        self.board.update(id=board_id, target="esp32c6", project_dir="firmware/esp-idf/app")
        self.board["resources"].update(psram_bytes=0, ram_bytes=524288)
        self.board["peripherals"]["display"].update(kind="color-lcd", part="CO5300", width=368, height=448,
                                                    color_bits=16)
        self.wiring["devices"]["buttons"]["pin"] = 17
        self.wiring["devices"]["display"] = dict(driver="co5300", cs_pin=6, reset_pin=-1, transfer_pixels=5888)
        self.wiring["buses"]["i2c"].update(sda_pin=11, scl_pin=7)
        self.wiring["buses"]["i2s"].update(mclk_pin=19, bclk_pin=20, ws_pin=22, din_pin=21, dout_pin=23)
        bus = self.wiring["buses"]["qspi"] = dict(spi_host=1, sclk_pin=0, data_pins=[1, 2, 3, 16], hz=40000000)
        self.assertEqual(self.validate(self.board, 0), set())
        from build import check_wiring
        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        def findings():
            errors = []
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append((code, path)))
            return errors

        bus["data_pins"] = [1, 2, 3, 4]
        self.assertEqual(findings(), [])
        self.assertIn(("STRAPPING_PIN", key + "3"), self.validate(self.board))
        bus["data_pins"] = [1, 2, 4, 3]
        self.assertIn(("STRAPPING_PIN", key + "2"), findings())
        bus["data_pins"] = [1, 2, 3, 15]
        self.assertIn(("STRAPPING_PIN", key + "3"), findings())
        bus["data_pins"] = [1, 2, 3, 4]
        self.board["id"] = "other-board"
        self.assertIn(("STRAPPING_PIN", key + "3"), findings())

    def test_waveshare_c6_amoled_straps_are_registered_exactly(self):
        from build import check_wiring
        from firmware import board_wiring

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32c6"]
        board_id = "waveshare-esp32-c6-touch-amoled-1-8-v2"
        self.assertEqual(set(chip["documented_straps"]), {board_id})
        self.board.update(id=board_id, target="esp32c6", project_dir="firmware/esp-idf/app")
        self.board["resources"].update(psram_bytes=0, ram_bytes=524288)
        self.board["peripherals"]["display"].update(kind="color-lcd", part="CO5300", width=368, height=448,
                                                    color_bits=16)
        buses, devices = self.wiring["buses"], self.wiring["devices"]
        devices["buttons"]["pin"] = 9
        devices["display"] = dict(driver="co5300", cs_pin=5, reset_pin=-1, transfer_pixels=5888)
        devices["audio"]["amp_pin"] = -1
        buses["i2c"].update(sda_pin=8, scl_pin=7)
        buses["i2s"].update(mclk_pin=19, bclk_pin=20, ws_pin=22, din_pin=21, dout_pin=23)
        buses["qspi"] = dict(spi_host=1, sclk_pin=0, data_pins=[1, 2, 3, 4], hz=40000000)

        def straps():
            errors = []
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append((code, path)))
            self.assertEqual({code for code, _ in errors} - {"STRAPPING_PIN"}, set())
            return {path for _, path in errors}

        self.assertEqual(self.validate(self.board, 0), set())
        board_wiring.validate(self.board)
        registered = {"/wiring/buses/qspi/data_pins/3", "/wiring/devices/display/cs_pin",
                      "/wiring/buses/i2c/sda_pin", "/wiring/devices/buttons/pin"}
        # Another board, including the vendor's rewired V3, inherits nothing.
        for other in ("waveshare-esp32-c6-touch-amoled-1-8-v3", "waveshare-esp32-c6-touch-amoled-1-8"):
            self.board["id"] = other
            self.assertEqual(straps(), registered)
            with self.assertRaisesRegex(board_wiring.WiringError, "strapping"):
                board_wiring.validate(self.board)
        self.board["id"] = board_id
        # A registered pin on another field, or another strap on a registered field, stays rejected.
        for bus, field, value, expected in (
                (buses["i2c"], "sda_pin", 9, "/wiring/buses/i2c/sda_pin"),
                (buses["i2c"], "scl_pin", 8, "/wiring/buses/i2c/scl_pin"),
                (devices["display"], "cs_pin", 15, "/wiring/devices/display/cs_pin"),
                (devices["buttons"], "pin", 15, "/wiring/devices/buttons/pin"),
                (buses["i2s"], "mclk_pin", 15, "/wiring/buses/i2s/mclk_pin"),
                (buses["qspi"], "data_pins", [4, 2, 3, 1], "/wiring/buses/qspi/data_pins/0")):
            with self.subTest(field=field, value=value):
                original = dict(bus)
                spare = dict(buses["i2c"]), dict(devices["buttons"])
                bus[field] = value
                if (field, value) == ("sda_pin", 9):
                    devices["buttons"]["pin"] = 17
                elif (field, value) == ("scl_pin", 8):
                    buses["i2c"]["sda_pin"] = 17
                self.assertEqual(straps(), {expected})
                with self.assertRaisesRegex(board_wiring.WiringError, "strapping"):
                    board_wiring.validate(self.board)
                bus.clear()
                bus.update(original)
                buses["i2c"].update(spare[0])
                devices["buttons"].update(spare[1])
        # Registration permits one use of the pin; it never permits sharing it.
        mclk = buses["i2s"]["mclk_pin"]
        for pin in sorted(chip["documented_straps"][board_id].values()):
            with self.subTest(shared=pin):
                buses["i2s"]["mclk_pin"] = pin
                errors = []
                check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append(code))
                self.assertIn("PIN_CONFLICT", errors)
                with self.assertRaises(board_wiring.WiringError):
                    board_wiring.validate(self.board)
        buses["i2s"]["mclk_pin"] = mclk
        self.assertEqual(self.validate(self.board, 0), set())

    def test_szpi_s3_straps_are_registered_exactly(self):
        from build import check_wiring
        from firmware import board_wiring

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32s3"]
        board_id = "lckfb-szpi-esp32s3"
        self.assertEqual(set(chip["documented_straps"]), {board_id, "m5stack-cores3-lite"})
        self.board.update(id=board_id, target="esp32s3", tier="T2", project_dir="firmware/esp-idf/app")
        self.board["resources"].update(psram_bytes=8388608)
        self.board["capabilities"].append("camera-mjpeg")
        self.board["peripherals"]["camera"] = dict(presence="required", part="GC2145", codec="mjpeg",
                                                   width=320, height=240)
        buses, devices = self.wiring["buses"], self.wiring["devices"]
        buses["i2c"].update(sda_pin=1, scl_pin=2)
        buses["i2s"].update(mclk_pin=38, bclk_pin=14, ws_pin=13, din_pin=12, dout_pin=45)
        devices["buttons"]["pin"] = 0
        devices["audio"]["amp_pin"] = -1
        camera = devices["camera"] = dict(driver="dvp", xclk_pin=5, xclk_hz=20000000, xclk_timer=1, xclk_channel=1,
                                          data_pins=[16, 18, 8, 17, 15, 6, 4, 9], vsync_pin=3, href_pin=46, pclk_pin=7)

        def findings():
            errors = []
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append((code, path)))
            return set(errors)

        registered = {("STRAPPING_PIN", path) for path in (
            "/wiring/devices/buttons/pin", "/wiring/devices/camera/vsync_pin",
            "/wiring/devices/camera/href_pin", "/wiring/buses/i2s/dout_pin")}
        self.assertEqual(findings(), set())
        board_wiring.validate(self.board)
        # The 2.x entry of the same board and any other design inherit nothing.
        for other in ("lckfb-esp32s3", "new-design"):
            self.board["id"] = other
            self.assertEqual(findings(), registered)
        self.board["id"] = board_id
        # The two camera pins are not interchangeable, and one registered pin serves one signal.
        camera.update(vsync_pin=46, href_pin=3)
        self.assertEqual(findings(), {("STRAPPING_PIN", "/wiring/devices/camera/vsync_pin"),
                                      ("STRAPPING_PIN", "/wiring/devices/camera/href_pin")})
        camera.update(vsync_pin=3, href_pin=46, xclk_pin=0)
        self.assertIn("PIN_CONFLICT", {code for code, _ in findings()})

    def test_i2c_probe_requires_unique_addresses_and_a_separate_bus(self):
        from build import check_wiring

        schema = self.validator("board")
        self.board.update(target="esp32s31", id="probe-example", project_dir="firmware/esp-idf/app")
        buses = self.wiring["buses"]
        buses["i2c"].update(port=1, sda_pin=56, scl_pin=3)
        probe = buses["i2c_probe"] = dict(
            bus=dict(port=0, sda_pin=0, scl_pin=1, hz=400000, pullup=True), addresses=[0x69, 0x55])
        schema.validate(self.board)
        for key in ("bus", "addresses"):
            with self.subTest(missing=key):
                value = probe.pop(key)
                self.assertFalse(schema.is_valid(self.board))
                probe[key] = value
        for addresses in ([], [0x69, 0x69], [7], [120], [False]):
            with self.subTest(addresses=addresses):
                probe["addresses"] = addresses
                self.assertFalse(schema.is_valid(self.board))
        probe["addresses"] = [0x69]
        for port in (0, 1):
            buses["i2c"]["port"] = probe["bus"]["port"] = port
            self.assertFalse(schema.is_valid(self.board))
            probe["bus"]["port"] = 1 - port
            schema.validate(self.board)
        probe["retries"] = 1
        self.assertFalse(schema.is_valid(self.board))
        del probe["retries"]
        probe["swap_qspi_clock_reset"] = True
        self.assertFalse(schema.is_valid(self.board))
        buses["qspi"] = dict(spi_host=1, sclk_pin=42, data_pins=[36, 51, 35, 12], hz=40000000)
        self.board["peripherals"]["display"].update(kind="color-lcd", part="CO5300", width=480, height=480,
                                                    color_bits=16)
        display = self.wiring["devices"]["display"] = dict(driver="co5300", cs_pin=50, reset_pin=-1,
                                                           transfer_pixels=11520)
        self.assertFalse(schema.is_valid(self.board))
        display["reset_pin"] = 44
        schema.validate(self.board)

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32s31"]
        for pin, code in ((3, "PIN_CONFLICT"), (26, "RESERVED_PIN"), (37, "STRAPPING_PIN")):
            probe["bus"]["sda_pin"] = pin
            errors = []
            check_wiring(self.board, chip, catalog, lambda key, path, *_: errors.append((key, path)))
            self.assertIn((code, "/wiring/buses/i2c_probe/bus/sda_pin"), errors)

    def test_szpi_s31_straps_require_exact_board_path_and_pin(self):
        from build import check_wiring

        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32s31"]
        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        szpi = "lckfb-szpi-esp32s31"
        reset = ("STRAPPING_PIN", "/wiring/devices/display/reset_pin")
        button = ("STRAPPING_PIN", "/wiring/devices/buttons/pin")
        amp = "/wiring/devices/audio/amp_pin"

        def findings(board_id, lcd, key, pa=10):
            devices = self.wiring["devices"]
            devices["display"]["reset_pin"] = lcd
            devices["buttons"]["pin"] = key
            devices["audio"]["amp_pin"] = pa
            self.board.update(id=board_id, target="esp32s31")
            errors = set()
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.add((code, path)))
            return errors

        self.assertEqual(findings(szpi, 37, 61), set())
        for other in ("other-s31", "espressif-esp-mosaico-v3"):
            with self.subTest(board=other):
                self.assertEqual(findings(other, 37, 61), {reset, button})
        self.assertEqual(findings(szpi, 61, 37), {reset, button})
        self.assertEqual(findings(szpi, 60, 61), {reset})
        self.assertEqual(findings(szpi, 37, 60), {button})
        for pin in (37, 61):
            with self.subTest(pin=pin):
                self.assertEqual(findings(szpi, 11, 9, pin), {("STRAPPING_PIN", amp)})
                self.assertEqual(findings(szpi, 37, 61, pin), {("PIN_CONFLICT", amp)})

    def test_mosaico_s31_only_registers_gpio37_as_i2s_bclk(self):
        from build import check_wiring

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32s31"]
        self.board.update(id="espressif-esp-mosaico-v3", target="esp32s31")
        i2s = self.wiring["buses"]["i2s"]
        i2s.update(mclk_pin=54, bclk_pin=37, ws_pin=49, din_pin=40, dout_pin=52)

        def findings():
            errors = []
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append((code, path)))
            return set(errors)

        bclk_error = ("STRAPPING_PIN", "/wiring/buses/i2s/bclk_pin")
        self.assertEqual(findings(), set())
        with self.subTest("different board"):
            self.board["id"] = "other-s31"
            self.assertEqual(findings(), {bclk_error})
        self.board["id"] = "espressif-esp-mosaico-v3"
        for pin in (60, 61):
            i2s["bclk_pin"] = pin
            self.assertEqual(findings(), {bclk_error})
        i2s.update(bclk_pin=49, ws_pin=37)
        self.assertEqual(findings(), {("STRAPPING_PIN", "/wiring/buses/i2s/ws_pin")})
        i2s["bclk_pin"] = 37
        self.assertIn("PIN_CONFLICT", {code for code, _ in findings()})

    def cores3_lite_routes(self):
        board_id = "m5stack-cores3-lite"
        self.board.update(id=board_id, target="esp32s3", tier="T2", project_dir="firmware/esp-idf/app")
        self.board["resources"].update(psram_bytes=8388608, octal_memory=False)
        self.board["capabilities"].append("camera-mjpeg")
        self.board["peripherals"]["camera"] = dict(presence="required", part="GC0308", codec="mjpeg",
                                                   width=320, height=240)
        # A wiring fixture with existing SPI and audio factories, not a panel or codec selection.
        self.board["peripherals"]["display"].update(kind="color-lcd", part="ST7789", width=320, height=240,
                                                    color_bits=16)
        buses, devices = self.wiring["buses"], self.wiring["devices"]
        buses["i2c"].update(sda_pin=12, scl_pin=11)
        buses["i2s"].update(mclk_pin=0, bclk_pin=34, ws_pin=33, din_pin=14, dout_pin=13)
        buses["spi"] = dict(spi_host=2, sclk_pin=36, mosi_pin=37, hz=40000000)
        devices["display"] = dict(driver="st7789", cs_pin=3, dc_pin=35, reset_pin=-1,
                                  backlight_pin=-1, transfer_pixels=3200)
        devices["camera"] = dict(driver="dvp", xclk_pin=-1, xclk_hz=24000000, xclk_timer=0, xclk_channel=0,
                                 data_pins=[39, 40, 41, 42, 15, 16, 48, 47], vsync_pin=46, href_pin=38,
                                 pclk_pin=45)
        return devices

    def test_cores3_lite_straps_are_registered_exactly(self):
        from build import check_wiring
        from firmware import board_wiring

        catalog = json.loads((self.schema / "devices.json").read_text())["devices"]
        chip = json.loads((self.schema / "chips.json").read_text())["chips"]["esp32s3"]
        devices = self.cores3_lite_routes()
        board_id, camera = self.board["id"], devices["camera"]

        def findings():
            errors = []
            check_wiring(self.board, chip, catalog, lambda code, path, *_: errors.append((code, path)))
            return set(errors)

        registered = {"/wiring/buses/i2s/mclk_pin": 0, "/wiring/devices/display/cs_pin": 3,
                      "/wiring/devices/camera/pclk_pin": 45, "/wiring/devices/camera/vsync_pin": 46}
        self.assertEqual(findings(), set())
        self.assertEqual(chip["documented_straps"][board_id], registered)
        board_wiring.validate(self.board)
        for other in ("lckfb-szpi-esp32s3", "other-board"):
            self.board["id"] = other
            self.assertEqual(findings(), {("STRAPPING_PIN", path) for path in registered})
            self.assertEqual(self.validate(self.board), findings())
        self.board["id"] = board_id
        camera.update(vsync_pin=45, pclk_pin=46)
        self.assertEqual(findings(), {("STRAPPING_PIN", "/wiring/devices/camera/vsync_pin"),
                                      ("STRAPPING_PIN", "/wiring/devices/camera/pclk_pin")})
        camera.update(vsync_pin=46, pclk_pin=45)
        devices["buttons"]["pin"] = 0
        self.assertIn("PIN_CONFLICT", {code for code, _ in findings()})

    def test_cores3_lite_device_contract(self):
        from firmware import board_wiring

        schema = self.validator("board")
        devices = self.cores3_lite_routes()
        parts = self.board["peripherals"]
        parts["display"]["part"] = "ILI9342C"
        panel = devices["display"]
        panel["driver"] = "ili9342c"
        self.wiring["hooks"] = ["init", "camera_power", "backlight"]
        parts["speaker"]["part"] = "AW88298"
        parts["microphone"]["part"] = "ES7210"
        audio = devices["audio"] = dict(driver="aw88298", amp_gain_db=15, mic_gain_db=24)
        adc = devices["adc"] = dict(driver="es7210", addresses=[0x40], tdm_slots=4, mic_slot=0, reference_slot=2)
        schema.validate(self.board)
        board_wiring.validate_contract(self.board)
        audio.update(address=0x36, i2c_hz=400000)
        panel.update(swap_xy=True, transfer_pixels=240)
        parts["display"].update(width=240, height=320)
        schema.validate(self.board)
        board_wiring.validate_contract(self.board)
        split = dict(rx=dict(i2s_port=0, bclk_pin=34, ws_pin=33, din_pin=14),
                     tx=dict(i2s_port=1, bclk_pin=4, ws_pin=5, dout_pin=13))
        for obj, key, value in (
                (self.wiring["buses"], "i2s", split),
                (audio, "amp_gain_db", 31), (audio, "amp_gain_db", True), (audio, "mic_gain_db", -1),
                (audio, "amp_pin", -1), (audio, "adc_address", 0x41), (audio, "address", 0x80),
                (adc, "reference_slot", 0), (panel, "backlight_pin", 0), (panel, "backlight_hz", 1000),
                (panel, "backlight_channel", 0), (panel, "backlight_active_low", False),
                (self.wiring, "hooks", ["amp"]), (self.wiring, "hooks", ["backlight", "backlight"])):
            with self.subTest(key=key, value=value):
                before = obj.copy()
                obj[key] = value
                self.assertFalse(schema.is_valid(self.board))
                with self.assertRaises(board_wiring.WiringError):
                    board_wiring.validate_contract(self.board)
                obj.clear()
                obj.update(before)
        del devices["adc"]
        self.assertFalse(schema.is_valid(self.board))
        with self.assertRaisesRegex(board_wiring.WiringError, "es7210"):
            board_wiring.validate_contract(self.board)
        devices["adc"] = adc
        for obj, key, value, path in (
                (self.board, "target", "esp32p4", "/wiring/devices/audio/driver"),
                (audio, "address", 0x40, "/wiring/devices/adc/addresses/0"),
                (parts["speaker"], "part", "ES8311", "/peripherals/speaker/part"),
                (parts["display"], "width", 320, "/peripherals/display/width"),
                (parts["display"], "color_bits", 24, "/peripherals/display/color_bits"),
                (panel, "transfer_pixels", 239, "/wiring/devices/display/transfer_pixels")):
            with self.subTest(key=key, value=value):
                previous = obj[key]
                obj[key] = value
                with self.assertRaises(board_wiring.WiringError) as caught:
                    board_wiring.validate_contract(self.board)
                obj[key] = previous
                self.assertEqual(caught.exception.path, path)
        del audio["address"]
        panel["touch_address"] = 0x36
        self.board["capabilities"].append("touch")
        parts["touch"] = dict(presence="required", part="FT5x06")
        with self.assertRaisesRegex(board_wiring.WiringError, "default codec address"):
            board_wiring.validate_contract(self.board)
        panel["touch_address"] = 0x38
        board_wiring.validate_contract(self.board)
        del audio["amp_gain_db"]
        self.assertIn(("REQUIRED", "/wiring/devices/audio/amp_gain_db"), self.validate(self.board))

    def test_spi_backlight_panel_and_amplifier_are_independently_selectable(self):
        from firmware import board_wiring

        schema = self.validator("board")
        self.wiring["hooks"] = ["backlight"]  # OLED has no backlight
        self.assertFalse(schema.is_valid(self.board))
        with self.assertRaisesRegex(board_wiring.WiringError, "backlight"):
            board_wiring.validate_contract(self.board)
        devices = self.cores3_lite_routes()
        parts = self.board["peripherals"]

        def supported():
            schema.validate(self.board)
            board_wiring.validate(self.board)
            self.assertEqual(self.validate(self.board, code=0), set())

        supported()
        del self.wiring["hooks"]
        devices["display"]["driver"] = "ili9342c"
        parts["display"]["part"] = "ILI9342C"
        supported()
        self.board["target"] = "esp32p4"
        with self.assertRaisesRegex(board_wiring.WiringError, "panel not supported"):
            board_wiring.validate_contract(self.board)
        self.board["target"] = "esp32s3"
        devices["display"]["driver"] = "st7789"
        parts["display"]["part"] = "ST7789"
        devices["audio"] = dict(driver="aw88298", amp_gain_db=15, mic_gain_db=24)
        devices["adc"] = dict(driver="es7210", addresses=[0x40], tdm_slots=4, mic_slot=0, reference_slot=2)
        parts["speaker"]["part"] = "AW88298"
        parts["microphone"]["part"] = "ES7210"
        supported()

    def test_launcher_wifi_only_accepts_storage_identifiers(self):
        schema = self.validator("board")
        schema.validate(self.board)
        source = dict(partition="sysmeta", namespace="shared", keys=["wifi_ssid", "wifi_password"])
        self.wiring["launcher_wifi"] = source
        schema.validate(self.board)
        for field in source:
            with self.subTest(missing=field):
                self.wiring["launcher_wifi"] = {k: v for k, v in source.items() if k != field}
                self.assertFalse(schema.is_valid(self.board))
        for change in (dict(partition=""), dict(partition="bad\n"), dict(namespace="bad name"),
                       dict(namespace=None), dict(keys=["one", 2]), dict(write_back=True),
                       dict(ssid="invalid"), dict(password="invalid"), dict(keys=["only"]),
                       dict(keys=["same", "same"]), dict(keys=["one", "two", "three"]),
                       dict(keys=["one", "a" * 16]), dict(keys=["one", "two\n"])):
            with self.subTest(change=change):
                self.wiring["launcher_wifi"] = dict(source, **change)
                self.assertFalse(schema.is_valid(self.board))
        hosted = json.loads((self.root / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json").read_text())
        schema.validate(hosted)
        hosted["wiring"]["launcher_wifi"] = source
        self.assertFalse(schema.is_valid(hosted))

    def test_profile_model_is_explicit_ascii(self):
        from firmware import board_codegen

        def reported():
            code = board_codegen.render(self.board, json.dumps).decode("ascii")
            return re.search(r'\.profile_model = "([^"]*)"', code).group(1)

        self.board.update(id="new-design", model="Fixture", revision="V2", project_dir="firmware/esp-idf/app")
        self.wiring["buses"]["i2s"]["mclk_pin"] = 3
        self.assertEqual(reported(), "Fixture-V2")
        self.board["profile_model"] = "ALREADY-REPORTED V1.0"
        self.assertEqual(reported(), "ALREADY-REPORTED V1.0")
        validator = self.validator("board")
        self.assertTrue(validator.is_valid(self.board))
        for bad in ("", " LEADING", "TRAILING ", "\u5b9e\u6218\u6d3e", "A\nB", "A\n", None, 7):
            with self.subTest(value=bad):
                self.board["profile_model"] = bad
                self.assertFalse(validator.is_valid(self.board))
                with self.assertRaises(ManifestError):
                    registry.validate_manifest(self.root, Path("board.json"), self.board, {}, {}, check_project=False)

    def test_c6_requires_real_internal_memory_budget(self):
        from firmware import board_wiring
        self.board.update(id="fixture-c6", target="esp32c6", tier="T1", project_dir="firmware/esp-idf/app")
        self.board["resources"].update(psram_bytes=0, ram_bytes=524288)
        self.board["capabilities"].remove("display")
        self.board["peripherals"]["display"] = {"presence": "absent"}
        del self.wiring["devices"]["display"]
        self.wiring["devices"]["buttons"]["pin"] = 17
        self.wiring["buses"]["i2s"].update(mclk_pin=19, bclk_pin=20, ws_pin=22, din_pin=21, dout_pin=23)
        self.assertEqual(self.validate(self.board, 0), set())
        board_wiring.validate(self.board)
        resources = self.board["resources"]
        del resources["ram_bytes"]
        self.assertIn(("REQUIRED", "/resources/ram_bytes"), self.validate(self.board))
        with self.assertRaises(board_wiring.WiringError):
            board_wiring.validate(self.board)
        resources["ram_bytes"] = 524288
        for obj, key, value in ((self.board, "tier", "T2"),
                                (self.board, "capabilities", self.board["capabilities"] + ["aec"]),
                                (self.board["resources"], "psram_bytes", 8388608),
                                (self.board["resources"], "octal_memory", True),
                                (self.board["resources"], "ram_bytes", None),
                                (self.board["resources"], "ram_bytes", False),
                                (self.board["resources"], "ram_bytes", True),
                                (self.board["resources"], "ram_bytes", 0),
                                (self.board["resources"], "ram_bytes", -1),
                                (self.board["resources"], "ram_bytes", 1.5),
                                (self.board["resources"], "ram_bytes", 524289)):
            with self.subTest(key=key):
                original = obj.get(key)
                obj[key] = value
                self.assertTrue(self.validate(self.board))
                with self.assertRaises(board_wiring.WiringError):
                    board_wiring.validate(self.board)
                if original is None:
                    del obj[key]
                else:
                    obj[key] = original

    def test_headless_and_flash_sizes(self):
        validator = self.validator("board")
        self.board["peripherals"]["display"] = {"presence": "absent"}
        self.board["capabilities"].remove("display")
        del self.wiring["devices"]["display"]
        for size in (4, 8, 16, 32):
            self.board["resources"].update(flash_bytes=size << 20, ram_bytes=262144)
            validator.validate(self.board)
        self.assertEqual(self.validate(self.board, 0), set())
        self.wiring["devices"]["network"]["driver"] = "hosted"
        self.wiring["buses"]["sdio"] = {"clk_pin": 3, "cmd_pin": 11, "data_pins": [18, 19, 20, 21], "reset_pin": 2}
        self.assertIn(("DRIVER_TARGET", "/wiring/devices/network/driver"), self.validate(self.board))
        self.board["capabilities"].append("display")
        self.assertFalse(validator.is_valid(self.board))

    def test_es8389_default_address_and_pa_rail(self):
        from firmware import board_codegen, board_smoke
        from firmware.platforms import esp_idf, esp_idf_project

        def compile_generated():
            code = board_codegen.render(self.board, json.dumps)
            with tempfile.TemporaryDirectory() as tmp:
                source = Path(tmp) / "xiaotai_board_gen.c"
                source.write_bytes(code)
                board_smoke.compile_board(Path(__file__).resolve().parents[2], source, Path(tmp))
            self.assertIn(b"xiaotai_board_hook_init(s_i2c)", code)
            return code.decode("ascii")

        self.board["target"] = "esp32s31"
        devices = self.wiring["devices"]
        devices["audio"] = dict(driver="es8389", amp_pin=10, mic_gain_db=24)
        self.wiring["hooks"] = ["init", "amp_power"]
        for role in ("speaker", "microphone"):
            self.board["peripherals"][role]["part"] = "ES8389"
        esp_idf.validate_contract(self.board)
        devices["display"]["address"] = 16
        with self.assertRaisesRegex(esp_idf.WiringError, "default codec address"):
            esp_idf.validate_contract(self.board)
        devices["display"]["address"] = 60
        code = compile_generated()
        self.assertIn('#include "xiaotai/drivers/audio_es8389.h"', code)
        self.assertIn("xiaotai_audio_es8389_create", code)
        self.assertIn(".address = 16", code)
        self.assertIn(".amp = xiaotai_board_hook_amp_power", code)
        esp_idf_project.prune_wiring(self.wiring, {"audio"})
        self.assertEqual(self.wiring["hooks"], ["init"])
        code = compile_generated()
        self.assertNotIn("amp_power", code)
        self.assertNotIn("es8389", code)

    def test_es8389_shared_i2s_and_amp_power_schema(self):
        validator = self.validator("board")
        devices = self.wiring["devices"]
        validator.validate(self.board)
        self.wiring["hooks"] = ["amp_power"]
        self.assertFalse(validator.is_valid(self.board))  # ES8311
        del self.wiring["hooks"]

        audio = dict(driver="es8389", amp_pin=0, mic_gain_db=24)
        devices["audio"] = audio
        validator.validate(self.board)
        for change in (dict(address=17), dict(mic_gain_db=23), dict(amp_pin=-1), dict(unknown=1)):
            with self.subTest(change=change):
                devices["audio"] = {**audio, **change}
                self.assertFalse(validator.is_valid(self.board))

        devices["audio"] = dict(audio, address=16, amp_pin=10)
        validator.validate(self.board)
        self.wiring["hooks"] = ["amp_power"]
        validator.validate(self.board)
        for hooks in (["amp"], ["amp", "amp_power"]):
            with self.subTest(hooks=hooks):
                self.wiring["hooks"] = hooks
                self.assertFalse(validator.is_valid(self.board))
        del self.wiring["hooks"]
        self.wiring["buses"]["i2s"] = dict(
            rx=dict(i2s_port=0, bclk_pin=34, ws_pin=33, din_pin=14),
            tx=dict(i2s_port=1, bclk_pin=15, ws_pin=16, dout_pin=17),
        )
        self.assertFalse(validator.is_valid(self.board))

    def test_closed_fields_and_hooks(self):
        validator = self.validator("board")
        for target, name, value in (
            (self.board, "capabilities", ["dispaly"]),
            (self.wiring["buses"]["i2s"], "dma_frames", True),
            (self.wiring["devices"]["display"], "cs_pin", 1),
            (self.wiring["devices"]["audio"], "addres", 20),
            (self.wiring, "hooks", ["amp"]),
            (self.wiring, "hooks", ["camera_power"]),
            (self.wiring, "hooks", ["init", "init"]),
            (self.wiring, "hooks", ["custom"]),
        ):
            with self.subTest(field=name, value=value):
                original = target.copy()
                target[name] = value
                self.assertFalse(validator.is_valid(self.board))
                target.clear()
                target.update(original)
        self.wiring["devices"]["audio"]["amp_pin"] = -1
        self.wiring["hooks"] = ["init", "amp"]
        validator.validate(self.board)

    def validate(self, data=None, code=2):
        import subprocess

        self.validator("board")
        with tempfile.TemporaryDirectory() as tmp:
            command = [sys.executable, str(self.root / "tools/build.py")]
            if data is None:
                command += ["--validate", "--json"]
            else:
                path = Path(tmp) / "board.json"
                path.write_text(json.dumps(data))
                command += ["--validate-only", str(path), "--format", "json"]
            result = subprocess.run(command, capture_output=True, encoding="utf-8")
            self.assertEqual(result.returncode, code, result.stdout + result.stderr)
            self.assertEqual(result.stderr, "")
            errors = json.loads(result.stdout)
            self.validator("errors").validate(errors)
            return {(e["code"], e["path"]) for e in errors}

    def test_registered_boards(self):
        self.assertGreaterEqual(len(load_boards(self.root)), 9)
        self.assertEqual(self.validate(code=0), set())

    def test_bk7258_managed_wiring_diagnostics(self):
        from firmware import board_wiring

        def fixture(vendor):
            return json.loads((self.schema / f"fixtures/{vendor}-bk7258-v3.json").read_text())

        for vendor in ("lckfb", "mgkfb"):
            self.assertEqual(self.validate(fixture(vendor), 0), set())
        separate = fixture("lckfb")
        separate["sdk_managed"]["touch"].update(i2c_bus="sim_i2c0", scl_pin=0, sda_pin=1,
                                                 shared_with_camera_sccb=False)
        self.assertEqual(self.validate(separate, 0), set())
        for vendor, pointer, value, error in (
            ("mgkfb", "sdk_managed/display/left/bus", 0, "/sdk_managed/display/right/bus"),
            ("mgkfb", "sdk_managed/display/right/bus", 1, "/sdk_managed/display/right/bus"),
            ("lckfb", "sdk_managed/touch/i2c_bus", "sim_i2c0", "/sdk_managed/touch/i2c_bus"),
            ("lckfb", "sdk_managed/camera/mclk_pin", 10, "/sdk_managed/camera/mclk_pin"),
            ("mgkfb", "sdk_managed/buttons/2/role", "volume_up", "/sdk_managed/buttons/2/role"),
            ("mgkfb", "peripherals/buttons/count", 2, "/peripherals/buttons/count"),
            ("lckfb", "peripherals/display/count", 2, "/peripherals/display/count"),
            ("mgkfb", "sdk_managed/buttons/1/pin", 12, "/sdk_managed/buttons/1/pin"),
        ):
            with self.subTest(pointer=pointer):
                board = fixture(vendor)
                node = board
                *keys, field = pointer.split("/")
                for key in keys:
                    node = node[int(key) if key.isdigit() else key]
                node[field] = value
                self.assertIn(("HARDWARE", error), self.validate(board))
                with self.assertRaises(board_wiring.WiringError) as raised:
                    board_wiring.validate(board)
                self.assertEqual(raised.exception.path, error)

    def test_ac07_correct_and_recheck(self):
        bus = self.wiring["buses"]["i2c"]
        bus.update(sda_pin=1, pulup=True)
        del bus["pullup"]
        self.board["resources"]["reserved_bytes"] = {"flash_bytes": 16777217}
        self.assertEqual(self.validate(self.board), {
            ("UNKNOWN_FIELD", "/wiring/buses/i2c/pulup"),
            ("REQUIRED", "/wiring/buses/i2c/pullup"),
            ("PIN_CONFLICT", "/wiring/buses/i2c/scl_pin"),
            ("OVER_BUDGET", "/resources/reserved_bytes/flash_bytes"),
        })
        bus.update(sda_pin=0, pullup=bus.pop("pulup"))
        del self.board["resources"]["reserved_bytes"]
        self.assertEqual(self.validate(self.board, 0), set())

    def test_reserved_and_strapping_pins(self):
        for pin, code in ((2, "STRAPPING_PIN"), (12, "RESERVED_PIN"), (22, "INVALID_PIN")):
            self.wiring["buses"]["i2c"]["sda_pin"] = pin
            self.assertIn((code, "/wiring/buses/i2c/sda_pin"), self.validate(self.board))

    def test_indexed_pin_and_missing_driver_parameter(self):
        board = json.loads((self.root / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json").read_text())
        board["wiring"]["buses"]["sdio"]["data_pins"][2] = 7
        del board["wiring"]["devices"]["display"]["cs_pin"]
        self.assertEqual(self.validate(board), {
            ("PIN_CONFLICT", "/wiring/buses/sdio/data_pins/2"),
            ("REQUIRED", "/wiring/devices/display/cs_pin"),
        })

    def test_bad_input_paths(self):
        self.board["peripherals"]["touch"]["bad/key~"] = 0
        self.board["resources"]["reserved_bytes"] = {"bad/key~": 1}
        self.board["wiring"]["devices"]["audio"]["amp_pin"] = True
        errors = self.validate(self.board)
        self.assertIn(("UNKNOWN_FIELD", "/peripherals/touch/bad~1key~0"), errors)
        self.assertIn(("SCHEMA", "/wiring/devices/audio/amp_pin"), errors)
        self.assertIn(("SCHEMA", ""), self.validate([]))

    def test_octal_and_undocumented_straps(self):
        self.board["id"] = "new-design"
        self.assertIn(("STRAPPING_PIN", "/wiring/buses/i2s/mclk_pin"), self.validate(self.board))
        self.board["target"] = "esp32s3"
        self.wiring["buses"]["i2c"].update(sda_pin=33, scl_pin=27)
        self.assertEqual(self.validate(self.board), {
            ("RESERVED_PIN", "/wiring/buses/i2c/sda_pin"),
            ("RESERVED_PIN", "/wiring/buses/i2c/scl_pin"),
        })
        self.board["resources"]["octal_memory"] = False
        self.wiring["buses"]["i2c"]["scl_pin"] = 1
        self.assertEqual(self.validate(self.board, 0), set())

    def test_memory_limits(self):
        resources = self.board["resources"]
        resources.update(ram_bytes=1024, psram_bytes=0,
                         reserved_bytes={"ram_bytes": 1025, "psram_bytes": 1})
        self.assertEqual(self.validate(self.board), {
            ("OVER_BUDGET", "/resources/reserved_bytes/ram_bytes"),
            ("OVER_BUDGET", "/resources/reserved_bytes/psram_bytes"),
        })
        resources["reserved_bytes"].update(ram_bytes=1024, psram_bytes=0)
        # The reservation fits by itself, but C3 must also fit runtime and Wi-Fi.
        self.assertEqual(self.validate(self.board), {("HARDWARE", "/resources/ram_bytes")})
        resources["ram_bytes"] = 128 * 1024 + 1024
        self.assertEqual(self.validate(self.board, 0), set())

    def test_p4_extended_wiring_fields_match_board_schema(self):
        from firmware import board_wiring

        definitions = json.loads((self.schema / "board.schema.json").read_text())["$defs"]
        for role, driver in (("display", "st7701"), ("touch", "gt911"), ("adc", "es7210")):
            with self.subTest(role=role, driver=driver):
                self.assertIn(driver, board_wiring.EXTRA_DRIVERS[role])
                required, optional = board_wiring.FIELDS[driver]
                fields = definitions[driver]
                self.assertEqual(set(fields["required"]), {"driver", *required.split()})
                self.assertEqual(set(fields["properties"]) - set(fields["required"]), set(optional.split()))
        for section in ("dsi", "p4", "s3", "sdio"):
            with self.subTest(section=section):
                required, optional = board_wiring.FIELDS[section]
                fields = definitions[section]
                self.assertEqual(set(fields["required"]), set(required.split()))
                self.assertEqual(set(fields["properties"]) - set(fields["required"]), set(optional.split()))


def load_tests(loader, tests, pattern):
    import importlib.util

    suite = unittest.TestSuite(tests)
    root = Path(__file__).resolve().parents[2]
    for path in ("boards/schema/test_esp32p4.py", "tools/tests/test_s3_dual_ota.py"):
        spec = importlib.util.spec_from_file_location(f"_{Path(path).stem}", root / path)
        module = importlib.util.module_from_spec(spec)
        assert spec is not None and spec.loader is not None
        spec.loader.exec_module(module)
        suite.addTests(unittest.TestLoader().loadTestsFromModule(module))
    return suite


if __name__ == "__main__":
    unittest.main()
