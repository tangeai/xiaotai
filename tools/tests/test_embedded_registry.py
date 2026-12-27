# SPDX-License-Identifier: MIT
"""Validate embedded board drafts independently of a board SDK or a physical device."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from firmware import board_registry as registry, board_codegen, board_wiring  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
from test_linux_board_schema import example  # noqa: E402


def draft():
    board = example()
    board.update(target="rv1106", sdk={"name": "luckfox-pico-buildroot",
                                     "version": "824b817f889c2cbff1d48fcdb18ab494a68f69d1"})
    return board


def hosted():
    radio = {"target": "example", "roles": ["wifi"], "transport": {"bus": "sdio"},
             "firmware": {"stack": "custom-rpc", "provisioning": "manual"}}
    return {**draft(), "coprocessors": {"aux": radio, "radio": radio},
            "wiring": {"devices": {"network": {"driver": "hosted", "coprocessor": "radio"}}}}


class EmbeddedRegistry(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name).resolve() / "project \u5f20"
        for name in (gen.VERSION_FILE, gen.NEEDS_HEADER, gen.COMPANION, "product/interaction/profiles.json"):
            target = self.root / name
            target.parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(ROOT / name, target)
        project = self.root / "firmware/linux/app"
        project.mkdir(parents=True)
        (project / "CMakeLists.txt").touch()
        self.manifest = self.root / "boards/example/evaluation/board.json"
        self.manifest.parent.mkdir(parents=True)
        self.manifest.with_name("README.md").touch()

    def validate(self, board):
        return registry.validate_manifest(self.root, self.manifest, board, {}, {})

    def render(self, board):
        self.manifest.write_text(json.dumps(board), encoding="utf-8")
        return gen.render(self.root, self.manifest, self.root / gen.COMPANION)

    def test_lifecycle_and_resource_facts(self):
        board = draft()
        self.assertFalse(self.validate(board).released)
        with self.assertRaisesRegex(registry.ManifestError, "bring-up"):
            self.validate({**board, "status": "released"})
        self.validate({**board, "resources": {**board["resources"], "ddr_bytes": 268435456, "emmc_bytes": None}})
        for key, values in (("flash_bytes", (0, 1048576)), ("psram_bytes", (0, 4194304)),
                            ("ddr_bytes", (0, False, -2, "4MB")), ("emmc_bytes", (0, True, -1, 2.5)),
                            ("ram_bytes", (1024,))):
            for value in values:
                with self.subTest(key=key, value=value), self.assertRaises(registry.ManifestError):
                    self.validate({**board, "resources": {**board["resources"], key: value}})
        for field in ("ddr_bytes", "emmc_bytes"):
            corrupt = draft()
            del corrupt["resources"][field]
            with self.assertRaises(registry.ManifestError):
                self.validate(corrupt)

    def test_target_project_sdk_and_variant_are_explicit(self):
        board = draft()
        for change in ({"target": "linux"}, {"target": "esp32p4"}, {"target": "rv1106\n"},
                       {"target": "example-soc"}, {"platform": "host"}, {"platform": "esp-idf"},
                       {"sdk": {**board["sdk"], "version": "0" * 40}},
                       {"sdk": {**board["sdk"], "name": " "}},
                       {"project_dir": "firmware/linux/xiaotai-linux-sample"},
                       {"status": None}, {"status": "other"}, {"schema_version": 1},
                       {"variants": [{"name": "alt", "default": True}]},
                       {"variants": board["variants"] + [{"name": "second", "default": False}]}):
            with self.subTest(change=change), self.assertRaises(registry.ManifestError):
                self.validate({**board, **change})
        del board["status"]
        with self.assertRaises(registry.ManifestError):
            self.validate(board)

    def test_incomplete_draft_is_not_a_registered_build(self):
        (self.root / "firmware/linux/app/CMakeLists.txt").unlink()
        with self.assertRaisesRegex(registry.ManifestError, "CMakeLists"):
            self.validate(draft())

    def test_distinct_boards_can_share_the_project(self):
        for name in ("first", "second"):
            folder = self.manifest.parent.with_name(name)
            folder.mkdir()
            (folder / "README.md").touch()
            (folder / "board.json").write_text(json.dumps({**draft(), "id": name}), encoding="utf-8")
        self.assertEqual({b.id for b in registry.load_boards(self.root)}, {"first", "second"})

    def test_no_implicit_mcu_build_or_release(self):
        board = self.validate(draft())
        with self.assertRaises(registry.ManifestError):
            registry.build_command(self.root, board, "default")
        builder = self.root / "tools/build_linux.py"
        builder.parent.mkdir()
        builder.touch()
        command, cwd = registry.build_command(self.root, board, "default")
        self.assertEqual(cwd, self.root)
        self.assertEqual(command, [sys.executable, "tools/build_linux.py", "--board",
                                   str(self.manifest), "--product", gen.COMPANION])
        with self.assertRaises(registry.ManifestError):
            registry.build_command(self.root, board, "default", release=True)
        with self.assertRaises(registry.ManifestError):
            registry.build_command(self.root, board, "unknown")
        with self.assertRaisesRegex(registry.ManifestError, "default product"):
            registry.build_command(self.root, board, "default", Path("products/other/product.json"))

    def test_cli_rejects_release_before_dispatch(self):
        board = draft()
        self.manifest.write_text(json.dumps(board), encoding="utf-8")
        script = self.root / "tools/build.py"
        script.parent.mkdir()
        shutil.copyfile(ROOT / "tools/build.py", script)
        builder = script.with_name("build_linux.py")
        builder.write_text("from pathlib import Path; Path('dispatched').touch()", encoding="ascii")
        dispatched = self.root / "dispatched"

        def build(*args, profile=""):
            env = dict(os.environ, PYTHONPATH=str(ROOT / "tools"), XIAOTAI_BUILD_PROFILE=profile)
            return subprocess.run([sys.executable, str(script), *args], cwd=self.root, env=env,
                                  capture_output=True, encoding="utf-8", timeout=30)

        for args, profile in ((["--release"], ""), (["--dry-run"], "release"), ([], "release")):
            with self.subTest(args=args, profile=profile):
                result = build("--board", board["id"], *args, profile=profile)
                self.assertEqual(result.returncode, 2, result.stderr)
                self.assertIn("release", result.stderr)
                self.assertFalse(dispatched.exists())
        result = build("--all", "--release")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(dispatched.exists())
        result = build("--board", board["id"])
        self.assertEqual(result.returncode, 0, result.stderr)
        # A zero exit code alone misses decoding failures on pipe reader threads.
        self.assertIn(self.root.name, result.stdout)
        self.assertTrue(dispatched.exists())

    def test_strict_and_registry_gates_agree(self):
        board = draft()
        board["project_dir"] = "./firmware/linux/app"
        board["sdk"] = {"name": "buildroot", "version": "2024.02.1"}
        self.assertEqual(self.validate(board).project_dir, registry.LINUX_APP)
        cases = (
                ({"status": "released"}, "/status"),
                ({"target": "other-soc"}, "/target"),
                ({"project_dir": "firmware/other/app"}, "/project_dir"),
                ({"variants": [{"name": "other", "default": True}]}, "/variants"),
                ({"resources": {**board["resources"], "ddr_bytes": 0}}, "/resources/ddr_bytes"),
                ({"capabilities": board["capabilities"] + ["usb-cdc"]}, "/capabilities/6"),
                *(({"sdk": {**board["sdk"], "version": ref}}, "/sdk/version")
                  for ref in ("HEAD", "main", "Master", "latest", "main\\n")))
        for changes, pointer in cases:
            for validate in (self.validate, lambda b: registry.validate_board_facts(self.root, self.manifest, b)):
                with self.subTest(changes=changes, validate=validate.__name__):
                    with self.assertRaises(registry.ManifestError) as error:
                        validate({**board, **changes})
                    self.assertEqual(error.exception.path, pointer)

    def test_linux_validation_entry(self):
        try:
            import jsonschema  # noqa: F401
        except ImportError:
            self.skipTest("jsonschema unavailable")
        import build
        board = {**draft(), "project_dir": "./firmware/linux/app"}
        for changes, pointer in (({}, None), ({"status": "released"}, "/status"),
                                 ({"variants": [{"name": "alt", "default": True}]}, "/variants")):
            self.manifest.write_text(json.dumps({**board, **changes}), encoding="utf-8")
            errors = build.contract_errors(ROOT, self.manifest)
            self.assertEqual([issue["path"] for issue in errors], [] if pointer is None else [pointer], errors)

    def test_network_wiring_is_not_a_physical_button_limit(self):
        for board in (draft(), hosted()):
            self.assertIsNone(board_wiring.button_capacity(board))
            board["capabilities"].append("buttons")
            board["peripherals"]["buttons"] = {"presence": "required", "count": 1}
            board["keys"] = [{"name": "main", "role": "user", "software_readable": True}]
            with self.assertRaisesRegex(registry.ManifestError, "buttons") as error:
                self.validate(board)
            self.assertEqual(error.exception.path, "/capabilities/6")

    def test_network_routes_and_external_sources(self):
        for base, caps, kinds in (
                (draft(), ["ethernet"], ["ETHERNET"]),
                (draft(), ["wifi-hosted"], ["WIFI_COPROCESSOR"]),
                (hosted(), ["wifi"], ["WIFI_COPROCESSOR"]),
                (hosted(), ["ethernet", "wifi-hosted", "wifi"], ["WIFI", "WIFI_COPROCESSOR", "ETHERNET"])):
            with self.subTest(caps=caps):
                board = {**base, "capabilities": base["capabilities"][:-1] + caps}
                self.validate(board)
                table = board_codegen.render_integrated(board, json.dumps).decode("ascii")
                self.assertEqual([line.split("XIAOTAI_NETWORK_")[1].split("}")[0]
                                  for line in table.splitlines() if ".kind = XIAOTAI_NETWORK_" in line], kinds)
        with self.assertRaisesRegex(registry.ManifestError, "network"):
            self.validate({**hosted(), "capabilities": draft()["capabilities"][:-1] + ["ethernet"]})
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "README.md").touch()
            product = Path(folder) / "product.json"
            shutil.copyfile(self.root / gen.COMPANION, product)
            for board in (draft(), hosted()):
                external = Path(folder) / "board.json"
                external.write_text(json.dumps(board), encoding="utf-8")
                outputs = gen.render(self.root, external, product)
                self.assertIn(b"external/example-evaluation-board/board.json",
                              b"".join(outputs.values()))

    def test_only_logical_network_routes(self):
        board = hosted()
        self.validate(board)
        for network in ({"driver": "hosted", "coprocessor": "missing"},
                        {"driver": "hosted", "coprocessor": "radio", "gpio": 2},
                        {"driver": "hosted"}, {"driver": "wrong", "coprocessor": "radio"}):
            with self.subTest(network=network), self.assertRaises(registry.ManifestError):
                self.validate({**board, "wiring": {"devices": {"network": network}}})
        for wiring in ({}, {"p4": {}}, {**board["wiring"], "buses": {}}, {"devices": []}):
            with self.subTest(wiring=wiring), self.assertRaises(registry.ManifestError):
                self.validate({**board, "wiring": wiring})

    def test_codegen_from_selected_capabilities(self):
        for board in (draft(), hosted()):
            outputs = self.render({**board, "profile_model": "profile-1"})
            source = outputs["xiaotai_board_gen.c"].decode("ascii")
            self.assertIn('set(XIAOTAI_GENERATED_BOARD ON)', outputs[gen.CMAKE_NAME].decode())
            self.assertIn('.profile_model = "profile-1"', source)
            self.assertIn('.model = "example-evaluation-board"', source)
            self.assertIn('.profile_chip = "RV1106"', source)
            for role in ("mic", "speaker", "display", "touch", "camera"):
                self.assertIn("xiaotai_managed_" + role, source)
            self.assertIn(".network = get_network", source)
            self.assertNotIn("gpio", source)
            if "wiring" in board:
                self.assertIn(b'set(XIAOTAI_COPROCESSOR_KEY "radio")', outputs[gen.CMAKE_NAME])

    @unittest.skipUnless(shutil.which("cc"), "a host C compiler is required")
    def test_integrated_table_at_runtime(self):
        board = hosted()
        board["capabilities"] = ["display", "wifi", "wifi-hosted", "ethernet"]
        board["peripherals"]["display"].update(count=2, full_ui_capable=True)
        source = self.root / "table.c"
        source.write_bytes(board_codegen.render_integrated(board, json.dumps) + b'''
#include <assert.h>
#include <string.h>

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id) { (void)id; return NULL; }

const xiaotai_display_t *xiaotai_managed_display(void *ctx, size_t index)
{
    static const xiaotai_display_t panel = {
        .desc = {.flags = XIAOTAI_DISPLAY_DIMMABLE | XIAOTAI_DISPLAY_FULL_UI_LIMITED}
    };
    assert(ctx && !index);
    return &panel;
}

int main(void)
{
    const xiaotai_board_ops_t *ops = xiaotai_board_selected();
    assert(!strcmp(ops->identity.model, "example-evaluation-board"));
    assert(ops->init(ops->ctx) == XIAOTAI_OK);
    assert(ops->display(ops->ctx, 0)->desc.flags ==
           (XIAOTAI_DISPLAY_DIMMABLE | XIAOTAI_DISPLAY_FULL_UI_CAPABLE | XIAOTAI_DISPLAY_SCREENS(2)));
    assert(!ops->display(ops->ctx, 1));
    assert(ops->network(ops->ctx, 0)->desc.kind == XIAOTAI_NETWORK_WIFI);
    assert(ops->network(ops->ctx, 1)->desc.kind == XIAOTAI_NETWORK_WIFI_COPROCESSOR);
    assert(ops->network(ops->ctx, 2)->desc.kind == XIAOTAI_NETWORK_ETHERNET);
    assert(!ops->network(ops->ctx, 3));
    return 0;
}
''')
        includes = ("hal/include", "hal/adapters", "port/include", "port/linux/include")
        binary = self.root / ("table.exe" if os.name == "nt" else "table")
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *["-I" + str(ROOT / path) for path in includes], str(source), "-o", str(binary)],
                       check=True, timeout=30)
        subprocess.run([str(binary)], check=True, timeout=15)

    def test_network_only_excludes_stream_providers(self):
        source = board_codegen.render_integrated({**draft(), "capabilities": ["wifi"]}, json.dumps)
        self.assertIn(b".network = get_network", source)
        self.assertNotIn(b"xiaotai_managed_", source)
        self.assertNotIn(b"xiaotai_chip_query", source)
        self.assertNotIn(b"managed_parts.h", source)


if __name__ == "__main__":
    unittest.main()
