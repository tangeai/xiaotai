import hashlib
import json
from pathlib import Path
import sys
import tempfile
import unittest
import zipfile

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

    def test_layout_registry_matches_manifest_schema(self):
        root = Path(__file__).resolve().parents[2]
        profiles = json.loads((root / "product/interaction/profiles.json").read_text())
        schema = json.loads((root / "boards/schema/board.schema.json").read_text())
        variant = schema["properties"]["variants"]["items"]["properties"]
        self.assertEqual(set(profiles["layouts"]), set(variant["layout_profile"]["enum"]))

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

    def test_registered_headless_board_supplies_version_and_release_identity(self):
        from firmware.firmware_version import read_board_version
        from release_firmware import release_plan

        root = self.make_root()
        self.write_manifest(root, self.manifest())
        (root / "project/CMakeLists.txt").write_text('set(PROJECT_VER "3.2.1")\n')
        self.assertEqual(str(read_board_version(root, "vendor-model")), "3.2.1")

        payload = b"app"
        record = {"path": "app.bin", "size_bytes": len(payload),
                  "sha256": hashlib.sha256(payload).hexdigest()}
        package = root / "vendor-model-3.2.1+build.2-validation.zip"
        manifest = {"board_id": "vendor-model", "project_version": "3.2.1+build.2",
                    "application": record, "files": [record],
                    "verification_status": "BUILD_VERIFIED_HIL_PENDING"}
        with zipfile.ZipFile(package, "w") as archive:
            archive.writestr("MANIFEST.json", json.dumps(manifest))
            archive.writestr("app.bin", payload)

        plan = release_plan(package, root=root)
        self.assertEqual(plan["tag"], "vendor-model-v3.2.1")
        self.assertEqual(plan["title"], "Model v3.2.1 · build.2")
        self.assertEqual(plan["asset"], package.name)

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


if __name__ == "__main__":
    unittest.main()
