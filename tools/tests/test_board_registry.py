import json
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from firmware.board_registry import ManifestError, build_command, load_boards  # noqa: E402


class BoardRegistryTest(unittest.TestCase):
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
                              cmake.read_text())
        self.assertFalse(catalog)

    def test_layout_requires_matching_font_size(self):
        for size in (None, 24, True, '16'):
            with self.subTest(size=size):
                root = self.make_root()
                self.write_manifest(root, self.manifest())
                path = root / 'product/interaction/profiles.json'
                data = json.loads(path.read_text())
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
        root = Path(temp.name)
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

    def make_line_product(self, root: Path, *, name="xiaotai-demo", board="vendor/demo",
                          target="esp32s3") -> Path:
        product = root / "firmware" / "xiaotai-esp32" / "products" / name
        product.mkdir(parents=True)
        (product / "product.json").write_text(
            json.dumps({"schema": 1, "name": name, "board": board}), encoding="utf-8"
        )
        package = root / "firmware" / "xiaotai-esp32" / "boards" / board
        package.mkdir(parents=True)
        (package / "board.json").write_text(
            json.dumps({"schema": 1, "target": target}), encoding="utf-8"
        )
        return product

    def line_manifest(self, **updates):
        data = self.manifest(
            platform="xiaotai-esp32",
            target="esp32s3",
            project_dir="firmware/xiaotai-esp32/products/xiaotai-demo",
        )
        data.update(updates)
        return data

    def test_selects_xiaotai_esp32_line_build_entry(self):
        root = self.make_root()
        self.make_line_product(root)
        variant = {"default": False, "interaction_profile": "headless-key", "layout_profile": "none"}
        self.write_manifest(root, self.line_manifest(variants=[
            {**variant, "name": "default", "default": True},
            {**variant, "name": "diagnostics"},
        ]))
        board = load_boards(root)[0]
        command, cwd = build_command(root, board, "default")
        self.assertEqual(
            command, ["python3", "scripts/build.py", "vendor/demo", "--name", "xiaotai-demo"]
        )
        self.assertEqual(cwd, root / "firmware" / "xiaotai-esp32")
        command, _ = build_command(root, board, "diagnostics")
        self.assertEqual(command[-2:], ["--variant", "diagnostics"])

    def test_rejects_line_target_that_differs_from_board_package(self):
        root = self.make_root()
        self.make_line_product(root, target="esp32p4")
        self.write_manifest(root, self.line_manifest())
        with self.assertRaisesRegex(ManifestError, "differs from board package"):
            load_boards(root)

    def test_rejects_line_project_outside_products(self):
        root = self.make_root()
        self.make_line_product(root)
        self.write_manifest(root, self.line_manifest(project_dir="project"))
        with self.assertRaisesRegex(ManifestError, "products/<product>"):
            load_boards(root)

    def test_rejects_line_product_named_differently_from_its_directory(self):
        root = self.make_root()
        product = self.make_line_product(root)
        (product / "product.json").write_text(
            json.dumps({"schema": 1, "name": "xiaotai-other", "board": "vendor/demo"}),
            encoding="utf-8",
        )
        self.write_manifest(root, self.line_manifest())
        with self.assertRaisesRegex(ManifestError, "must match its product directory"):
            load_boards(root)

    def test_rejects_line_product_without_board_package(self):
        root = self.make_root()
        product = self.make_line_product(root)
        (product / "product.json").write_text(
            json.dumps({"schema": 1, "name": "xiaotai-demo", "board": "vendor/missing"}),
            encoding="utf-8",
        )
        self.write_manifest(root, self.line_manifest())
        with self.assertRaisesRegex(ManifestError, "cannot read board package vendor/missing"):
            load_boards(root)

    def test_esp32s31_and_esp32c3_belong_only_to_the_line(self):
        for target in ("esp32s31", "esp32c3"):
            with self.subTest(target=target):
                root = self.make_root()
                self.write_manifest(root, self.manifest(target=target))
                with self.assertRaisesRegex(ManifestError, "does not belong"):
                    load_boards(root)

    def test_rejects_unknown_build_variant(self):
        root = self.make_root()
        self.write_manifest(root, self.manifest())
        board = load_boards(root)[0]
        with self.assertRaisesRegex(ManifestError, "unknown variant"):
            build_command(root, board, "missing")


if __name__ == "__main__":
    unittest.main()
