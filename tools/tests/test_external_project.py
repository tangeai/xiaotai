# SPDX-License-Identifier: MIT
"""Exercise real linked artifacts. Activate IDF 6.1 and set XIAOTAI_TEST_IDF=1
to also build all four S3 variants and compare the two S3 ELFs and images.
"""
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from firmware import board_smoke

ROOT = Path(__file__).resolve().parents[2]
MIB = 1024 * 1024
WITH_IDF = os.environ.get("XIAOTAI_TEST_IDF") == "1"


@unittest.skipUnless(importlib.util.find_spec("jsonschema"), "strict validation requires jsonschema")
class ExternalProject(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name) / "custom project"
        self.board = self.directory / "board.json"
        self.product = self.directory / "product.json"

    def cli(self, *args, code=0):
        result = subprocess.run([sys.executable, str(ROOT / "tools/build.py"), *args],
                                cwd=self.directory.parent, encoding="utf-8", capture_output=True)
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        return result.stdout

    def test_build_never_uses_local_idf_from_external_cwd(self):
        self.cli("init", self.directory)
        tools = self.directory / "tools"
        tools.mkdir()
        (tools / "idf.py").write_text("from pathlib import Path\nPath(__file__).with_suffix('.ran').touch()\n")
        marker = tools / "idf.ran"
        for index, value in enumerate((None, "", ".", "./tools/..")):
            with self.subTest(idf_path=value):
                marker.unlink(missing_ok=True)
                env = os.environ.copy()
                env.pop("IDF_PATH", None)
                if value is not None:
                    env["IDF_PATH"] = value
                result = subprocess.run([sys.executable, str(ROOT / "tools/build.py"), "build", ".",
                                         "--out", f"build-{index}"], cwd=self.directory, env=env,
                                        encoding="utf-8", capture_output=True)
                self.assertFalse(marker.exists(), "executed project-local tools/idf.py")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("IDF_PATH", result.stderr + result.stdout)
                self.assertFalse((self.directory / f"build-{index}").exists())

    def test_bootstrap_keeps_home_and_display_separate(self):
        for template in ("touch", "oled", "headless"):
            with self.subTest(template=template):
                path = self.directory / template
                self.cli("init", path, "--template", template)
                self.cli("build", path, "--generate-only", "--out", path / "out")
                project = path / "out/project"
                entry = (project / "main/main.c").read_text()
                self.assertNotRegex(entry, r"xiaotai_hal_display|xiaotai_display_t|->(?:open|present|set_backlight)"
                                           r"|xiaotai_ui_|status_panel|touch_ui|show_home")
                home = project / "generated/xiaotai_home.c"
                adapter = project / "generated/xiaotai_display_adapter.c"
                if template == "headless":
                    self.assertFalse(home.exists() or adapter.exists())
                    continue
                self.assertIn("xiaotai_app_home()", home.read_text())
                self.assertNotRegex(home.read_text(), r"xiaotai/hal|xiaotai_hal_|xiaotai_display_t|set_backlight")
                self.assertIn("xiaotai_hal_display(0)", adapter.read_text())
                self.assertNotRegex(adapter.read_text(), r"xiaotai_app_|xiaotai_ui_|XIAOTAI_PRODUCT_FEATURES")

    def test_headless_hardware_pointers(self):
        data = json.loads((ROOT / "boards/xmini/c3-v3/board.json").read_text())
        data["capabilities"].remove("display")
        del data["wiring"]["devices"]["display"], data["peripherals"]["display"]
        self.directory.mkdir()
        for obj, key, bad, pointer in (
            (data["wiring"]["devices"]["audio"], "alternate_address", 24, "/wiring/devices/audio"),
            (data["peripherals"]["speaker"], "sample_rate_hz", 8000, "/peripherals/speaker"),
            (data["wiring"]["buses"]["i2s"], "i2s_port", 1, "/wiring/buses/i2s"),
        ):
            original, obj[key] = obj[key], bad
            self.board.write_text(json.dumps(data))
            error, = json.loads(self.cli("--validate-only", self.board, "--json", code=2))
            self.assertEqual((error["code"], error["path"]), ("HARDWARE", pointer + "/" + key))
            obj[key] = original
        self.board.write_text(json.dumps(data))
        self.assertEqual(json.loads(self.cli("--validate-only", self.board, "--json")), [])

    def test_four_s3_assemblies(self):
        for template, flash, profile in (("headless", 4, "headless-key"), ("oled", 8, "display-key"),
                                         ("lcd", 16, "display-key"), ("touch", 32, "touch-full")):
            with self.subTest(template=template):
                path = self.directory / template
                self.cli("init", path, "--template", template, "--product", "doorbell")
                board = json.loads((path / "board.json").read_text())
                board["resources"].update(flash_bytes=flash * MIB, ram_bytes=400 * 1024)
                if template == "headless":
                    board["resources"]["psram_bytes"] = 0
                (path / "board.json").write_text(json.dumps(board))
                self.assertEqual(json.loads(self.cli("validate", path, "--json")), [])
                self.cli("build", path, "--out", path / "out", *([] if WITH_IDF else ["--generate-only"]))
                if WITH_IDF:
                    image = path / "out/build/xiaotai_app.bin"
                    self.assertLess(image.stat().st_size, flash * MIB - 65536)
                    print(template, image.stat().st_size, "bytes")
                project = path / "out/project"
                generated = project / "generated"
                board_smoke.compile_board(ROOT, generated / "xiaotai_board_gen.c", project)
                header = (generated / "xiaotai_product_config.h").read_text()
                self.assertIn(f'"{profile}"', header)
                self.assertIn(str(flash * MIB), header)
                self.assertNotIn(str(path), header)
                self.assertIn(f"FLASHSIZE_{flash}MB=y", (project / "sdkconfig.defaults").read_text())
                self.assertIn(hex(flash * MIB - 65536), (project / "partitions.csv").read_text().lower())
                self.assertNotIn("esp32-camera:", (project / "main/idf_component.yml").read_text())
                if template == "headless":
                    self.assertNotIn("display", (generated / "xiaotai_board_gen.c").read_text())
                    self.assertNotIn("CONFIG_SPIRAM=y", (project / "sdkconfig.defaults").read_text())

    def test_new_boards_do_not_inherit_the_storage_of_the_reference_board(self):
        """样板取自已发过早期固件的板：新板照抄它的存储位置，就会去读写别人的命名空间。"""
        reference = json.loads((ROOT / "boards/xmini/c3-v3/board.json").read_text())
        self.assertIn("legacy_storage", reference["migration"])
        for template in ("headless", "oled", "lcd", "touch"):
            with self.subTest(template=template):
                path = self.directory / template
                self.cli("init", path, "--only", "board", "--template", template)
                board = json.loads((path / "board.json").read_text())
                self.assertEqual(list(board["migration"]), ["stage"])
        self.assertEqual(list(board_smoke.new_board(ROOT)["migration"]), ["stage"])

    def test_single_manifest_defaults_and_safe_init(self):
        for kind in ("board", "product"):
            path = self.directory / kind
            self.cli("init", path, "--only", kind)
            source = path / (kind + ".json")
            before = source.read_bytes()
            self.cli("init", path, code=2)
            self.assertEqual(before, source.read_bytes())
            self.assertEqual([source], list(path.iterdir()))
            self.assertEqual([], json.loads(self.cli("validate", path)))
            self.cli("build", path, "--generate-only", "--out", path / "out")
            header = (path / "out/project/generated/xiaotai_product_config.h").read_text()
            self.assertIn('"companion"', header)
            self.assertIn('"example-touch"' if kind == "board" else '"xmini-c3-v3"', header)

    def test_camera_cost_and_source_follow_feature_selection(self):
        self.cli("init", self.directory, "--only", "product")
        self.board.write_bytes((ROOT / "boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json").read_bytes())
        for camera in (True, False):
            if not camera:
                product = json.loads(self.product.read_text())
                product["optional_features"] = []
                self.product.write_text(json.dumps(product))
            out = self.directory / str(camera)
            self.cli("build", self.directory, "--generate-only", "--out", out)
            project = out / "project"
            generated = project / "generated"
            costs = json.loads((generated / "budget.json").read_text())["components"]
            self.assertEqual(camera, "camera" in costs)
            self.assertEqual(camera, "video_call" in costs)
            self.assertEqual(camera, "xiaotai_hal_camera" in (generated / "xiaotai_3_0.cmake").read_text())
            self.assertEqual(camera, "camera_csi_create" in (generated / "xiaotai_board_gen.c").read_text())
            self.assertEqual(camera, "espressif/esp_video:" in (project / "main/idf_component.yml").read_text())

    def test_required_feature_cannot_be_silently_dropped(self):
        self.cli("init", self.directory, "--template", "headless")
        product = json.loads(self.product.read_text())
        product.update(required_features=["video_call"], optional_features=[])
        self.product.write_text(json.dumps(product))
        error, = json.loads(self.cli("validate", self.directory, code=2))
        self.assertEqual("product.json", error["file"])
        self.assertIn("video_call", error["message"])

    def test_c3_psram_capacity_at_project_entry_points(self):
        self.directory.mkdir()
        board = json.loads((ROOT / "boards/xmini/c3-v3/board.json").read_text())
        product = ROOT / "products/companion/product.json"
        for size in (None, 0, 8 * MIB):
            board["resources"]["psram_bytes"] = size
            self.board.write_text(json.dumps(board))
            code = 2 if size else 0
            for action in ("validate", "build"):
                with self.subTest(size=size, action=action):
                    out = self.directory / f"{action}-{size}"
                    args = ("--generate-only", "--out", out) if action == "build" else ()
                    output = self.cli(action, self.directory, *args, code=code)
                    if size:
                        error, = json.loads(output)
                        self.assertEqual(error["path"], "/resources/psram_bytes")
                    self.assertEqual(out.exists(), action == "build" and not size)
            with self.subTest(size=size, action="build_3_0"):
                out = self.directory / f"direct-{size}"
                result = subprocess.run([sys.executable, str(ROOT / "tools/build_3_0.py"),
                                         "--board", self.board, "--product", product, "--tirtc-dir", "",
                                         "--generate-only", "--out", out], text=True, capture_output=True)
                self.assertEqual(result.returncode, code, result.stdout + result.stderr)
                if size:
                    self.assertIn("PSRAM", result.stderr)
                self.assertEqual(out.exists(), not size)

    def test_budget_rejects_before_build(self):
        self.cli("init", self.directory)
        data = json.loads(self.board.read_text())
        resources = data["resources"]
        resources.update(ram_bytes=200000, psram_bytes=300000)
        resources["reserved_bytes"] = {k: resources[k] - 1 for k in ("flash_bytes", "ram_bytes", "psram_bytes")}
        self.board.write_text(json.dumps(data))
        product = json.loads(self.product.read_text())
        product["plugins"] = ["lua"]
        self.product.write_text(json.dumps(product))
        errors = json.loads(self.cli("build", self.directory, "--out", self.directory / "out", code=2))
        self.assertEqual({e["path"] for e in errors if e["code"] == "OVER_BUDGET"},
                         {"/resources/" + k for k in resources["reserved_bytes"]})
        self.assertFalse((self.directory / "out").exists())

    def test_refused_build_leaves_no_temporary_directory(self):
        """Without --out, the default directory appears only after every check."""
        temporary, updater = self.directory.parent / "tmp", self.directory / "factory/c6-updater.img"
        temporary.mkdir()
        updater.parent.mkdir(parents=True)
        # Only staging looks at the adjacent factory image, so the manifests themselves stay valid.
        shutil.copyfile(ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json", self.board)
        updater.touch()
        with mock.patch.dict(os.environ, TMPDIR=str(temporary)):
            error, = json.loads(self.cli("build", self.directory, "--generate-only", code=2))
            self.assertIn("factory updater", error["message"])
            self.assertEqual(list(temporary.iterdir()), [])
            updater.write_bytes(b"\xe9")
            output = self.cli("build", self.directory, "--generate-only")
        made, = temporary.iterdir()
        self.assertEqual(output.count(f"Output: {made.resolve()}"), 1, output)
        self.assertEqual((made / "project/factory/c6-updater.img").read_bytes(), b"\xe9")

    def test_linked_simulator_prunes_modules_and_ui(self):
        self.check_pruning("sim")

    @unittest.skipUnless(WITH_IDF, "set XIAOTAI_TEST_IDF=1 in an activated ESP-IDF 6.1 environment")
    def test_linked_firmware_prunes_modules_and_ui(self):
        self.check_pruning("build")

    def check_pruning(self, action):
        self.cli("init", self.directory, "--product", "doorbell")
        board = json.loads(self.board.read_text())
        board["resources"]["flash_bytes"] = 32 * MIB
        self.board.write_text(json.dumps(board))
        product = json.loads(self.product.read_text())
        symbols, sizes = [], []
        for name in ("full", "lean"):
            if name == "lean":
                product["optional_features"] = []
                product["interaction"].update(profile="headless-key", layout="none")
                self.product.write_text(json.dumps(product))
            out = self.directory / name
            output = self.cli(action, self.directory, "--out", out)
            if action == "sim":
                self.assertIn("home=doorbell", output)
                nm, exe = "nm", out / "host/xiaotai_sim"
                image = exe
            else:
                nm, exe = "xtensa-esp32s3-elf-nm", out / "build/xiaotai_app.elf"
                image = exe.with_suffix(".bin")
            listing = subprocess.check_output([nm, str(exe)], text=True)
            # Mach-O prefixes C symbols with one underscore. Ignore undefined references.
            defined = set()
            for line in listing.splitlines():
                parts = line.split()
                if len(parts) == 3 and parts[1] in ("T", "t", "D", "d", "R", "r", "S", "s"):
                    defined.add(parts[2].removeprefix("_") if action == "sim" and sys.platform == "darwin"
                                else parts[2])
            symbols.append(defined)
            sizes.append(image.stat().st_size)
            self.assertIn("xiaotai_call_module", symbols[-1])
        removed = ["xiaotai_ai_chat_module", "xiaotai_intercom_module", "xiaotai_contacts_init",
                   "xiaotai_ui_draw", "xiaotai_home_start", "xiaotai_frame_sink"]
        if action == "build":
            removed.append("xiaotai_display_st7789_create")
        for symbol in removed:
            self.assertIn(symbol, symbols[0])
            self.assertNotIn(symbol, symbols[1])
        print(action, "bytes full/lean:", sizes)
        self.assertLess(sizes[1], sizes[0])


if __name__ == "__main__":
    unittest.main()
