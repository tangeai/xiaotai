# SPDX-License-Identifier: MIT
"""Exercise the public builder. Native host tests must not need the board SDK."""
import copy
import importlib.util
import os
import re
import tarfile
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(Path(__file__).resolve().parent))
from firmware import board_codegen, board_registry as boards  # noqa: E402
import generate_3_0_config as gen  # noqa: E402
import tirtc_sources as sdk  # noqa: E402
import build_linux  # noqa: E402
import package_validation_firmware as packages  # noqa: E402

MANIFEST = ROOT / "boards/luckfox/pico-ultra-w/board.json"
PRODUCT = ROOT / "products/companion/product.json"
# Synthetic rejection cases use a PEM label only, with no key material.
KEY_MARKER = b"-----BEGIN %s-----" % b"PRIVATE KEY"


class LinuxBoard(unittest.TestCase):
    def test_surface_replay_links_fault_injection_with_both_task_ports(self):
        import run_terminal_tests as runner

        for native in (False, True):
            argv = ["run_terminal_tests.py", "--case", "surface", "--sanitize"]
            if native:
                argv.append("--native")
            with self.subTest(native=native), patch.object(sys, "argv", argv), \
                    patch.object(build_linux, "stage"), patch.object(subprocess, "run") as run:
                runner.main()
                commands = [call.args[0] for call in run.call_args_list]
                sources = {cmd[cmd.index("-c") + 1] for cmd in commands if "-c" in cmd}
                self.assertIn("port/linux/os.c" if native else "port/host/os.c", sources)
                self.assertIn("port/host/mem.c", sources)
                self.assertNotIn("port/linux/mem.c", sources)
                link, execute = commands[-2:]
                self.assertNotIn("-Wl,--wrap=xiaotai_mem_alloc", link)
                self.assertIn("-fsanitize=address,undefined", link)
                self.assertEqual(execute, [link[link.index("-o") + 1]])

    def test_linux_does_not_block_other_board_builds(self):
        import build
        registered = boards.load_boards(ROOT)
        linux = next(b for b in registered if b.id == "luckfox-pico-ultra-w")
        byle = next(b for b in registered if b.id == "ace86s-baseboard-v3")
        others = [b for b in registered if b not in (byle, linux)]
        with patch.dict("os.environ", XIAOTAI_BUILD_PROFILE=""), \
             patch.object(sys, "argv", ["build.py", "--all", "--dry-run"]), \
             patch.object(build, "print_build", return_value=([], ROOT)) as plan, \
             patch("builtins.print"):
            self.assertEqual(build.main(), 0)
        self.assertEqual([c.args[1].id for c in plan.call_args_list],
                         [b.id for b in others] + [byle.id, linux.id])

        for flags, profile in ((["--release"], ""), ([], "release")):
            with self.subTest(profile=profile), \
                 patch.dict("os.environ", XIAOTAI_BUILD_PROFILE=profile), \
                 patch.object(build, "load_boards", return_value=[byle, linux]), \
                 patch.object(build.subprocess, "run") as invoke, \
                 patch("builtins.print") as output:
                with patch.object(sys, "argv", ["build.py", "--all", *flags]):
                    self.assertEqual(build.main(), 0)
                    output.assert_any_call(f"Skipping {byle.id}: Byle supports diagnostic links only.")
                    output.assert_any_call(f"Skipping {linux.id}: Linux application builds are local only.")
                with patch.object(sys, "argv", ["build.py", "--board", linux.id, *flags]):
                    self.assertEqual(build.main(), 2)
                invoke.assert_not_called()

    def test_ultra_w_cli_rejects_missing_sdk_before_downloading(self):
        tool = ROOT / "tools/build_rv1106.py"
        with tempfile.TemporaryDirectory() as tmp:
            run = subprocess.run([sys.executable, str(tool), "--sdk", str(Path(tmp) / "no-sdk")],
                                 cwd=tmp, text=True, capture_output=True)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("SDK_ROOT", run.stderr)
            self.assertNotIn("Traceback", run.stderr)
            self.assertFalse(list(Path(tmp).iterdir()))

    def test_ultra_w_builds_locally_and_keeps_last_good_kit_on_error(self):
        import build_rv1106 as kit

        with tempfile.TemporaryDirectory() as tmp:
            dist = Path(tmp) / "dist"
            calls = []

            def runner(cmd, **kwargs):
                calls.append(cmd)
                self.assertTrue(kwargs["check"])
                if "build_linux.py" in str(cmd[1]):
                    self.assertIn("--kws-voice-r2", cmd)
                    self.assertIn("--rga", cmd)
                    self.assertNotIn("--rknn-include", cmd)
                    folder = Path(cmd[cmd.index("--package-dir") + 1])
                    (folder / (cmd[cmd.index("--package") + 1] + ".tar")).write_bytes(b"app")
                else:
                    self.assertEqual(Path(cmd[1]).name, "pack_usb.py")
                    self.assertEqual(Path(cmd[cmd.index("--package") + 1]).read_bytes(), b"app")
                    output = Path(cmd[cmd.index("--output") + 1])
                    output.write_bytes(b"first" if len(calls) == 2 else b"partial")
                    if len(calls) > 2:
                        raise subprocess.CalledProcessError(1, cmd)

            with patch.object(kit.subprocess, "run", side_effect=runner):
                package = kit.build_usb(dist, {"SDK_ROOT": tmp, "TIRTC": tmp}, False, None)
                self.assertEqual(package, dist / "xiaotai-ultra-w.zip")
                self.assertEqual(package.read_bytes(), b"first")
                with self.assertRaises(subprocess.CalledProcessError):
                    kit.build_usb(dist, {"SDK_ROOT": tmp, "TIRTC": tmp}, False, None)
                self.assertEqual(package.read_bytes(), b"first")
                self.assertEqual(list(dist.iterdir()), [package])

    def test_ultra_w_basic_and_authorized_builds_keep_distinct_features(self):
        import build_rv1106 as kit

        with tempfile.TemporaryDirectory() as tmp:
            env = {"SDK_ROOT": tmp, "TIRTC": tmp}
            for basic, rknn in ((True, None), (False, Path(tmp))):
                with self.subTest(basic=basic), patch.object(
                        kit.subprocess, "run", side_effect=subprocess.CalledProcessError(1, "build")) as run:
                    with self.assertRaises(subprocess.CalledProcessError):
                        kit.build_usb(Path(tmp), env, basic, rknn)
                    args = run.call_args.args[0]
                    self.assertEqual("--kws-voice-r2" in args, not basic)
                    self.assertEqual("--rga" in args, not basic)
                    self.assertEqual("--rknn-include" in args, rknn is not None)
                    if rknn:
                        self.assertEqual(args[args.index("--rknn-include") + 1], rknn)
                    self.assertFalse(list(Path(tmp).iterdir()))

    def test_ultra_w_dependency_sources_stay_out_of_runtime_layers(self):
        import build_rv1106 as kit

        self.assertEqual(kit.CACHE, ROOT / "build/rv1106-deps")
        env = {}
        build_linux.configure_dependencies(env, kit.CACHE)
        for name in ("XT_LVGL_DIR", "KWS_WORK_ROOT", "KWS_RUNTIME", "DEPS_ROOT", "DEPS"):
            self.assertTrue(Path(env[name]).is_relative_to(kit.CACHE), name)
        overrides = {"KWS_RUNTIME": str(ROOT / "build/local-runtime"),
                     "DEPS_ROOT": str(ROOT / "build/local-media")}
        build_linux.configure_dependencies(overrides, kit.CACHE)
        self.assertEqual(Path(overrides["DEPS"]), ROOT / "build/local-media/install")
        self.assertEqual(Path(overrides["KWS_RUNTIME"]), ROOT / "build/local-runtime")

    def test_ultra_w_source_only_board_and_install_guide(self):
        self.assertLess((ROOT / "docs/images/boards/luckfox-pico-ultra-w.webp").stat().st_size, 50 * 1024)
        folder = MANIFEST.parent
        if (ROOT / ".git").exists():
            paths = subprocess.check_output(["git", "ls-files", "--", folder.relative_to(ROOT).as_posix()],
                                            cwd=ROOT, text=True).splitlines()
            self.assertNotEqual(paths, [])
            for name in paths:
                self.assertNotRegex(name.lower(), r"\.(?:zip|tar(?:\.gz)?|tgz|img|exe|dll|a|so(?:\.\d+)*)$")
        for suffix in ("", ".en"):
            root_doc = (ROOT / f"README{suffix}.md").read_text("utf-8")
            # A place in the board table does not imply a prebuilt release.
            table = next(block for block in root_doc.split("\n\n")
                         if block.startswith("|") and 'src="docs/images/boards/' in block)
            rows = [line for line in table.splitlines() if "`luckfox-pico-ultra-w`" in line]
            self.assertEqual(len(rows), 1, suffix)
            image, model, features, links = (cell.strip() for cell in rows[0].strip("|").split("|"))
            self.assertRegex(image, r'^<img src="docs/images/boards/luckfox-pico-ultra-w\.webp" '
                                    r'alt="[^"]+" width="180">$')
            self.assertIn("Luckfox Pico Ultra W", model)
            self.assertIn("Rockchip RV1106", model)
            self.assertTrue(model.endswith("<br>`luckfox-pico-ultra-w`"))
            self.assertIn("720×720", features)
            self.assertIn("MIS5001", features)
            self.assertEqual(len(links.split("<br>")), 2)
            for doc in [folder / "README.md", ROOT / f"docs/boards/luckfox-pico-ultra-w/README{suffix}.md"]:
                self.assertIn("docs/images/boards/luckfox-pico-ultra-w.webp", doc.read_text("utf-8"))
            anchor = "build-from-source" if suffix else "从源码编译"
            self.assertIn(f"boards/luckfox/pico-ultra-w/download/README.md#{anchor}", links)
            instructions = (folder / "download/README.md").read_text("utf-8")
            self.assertIn(f"docs/boards/luckfox-pico-ultra-w/README{suffix}.md#", instructions)
            self.assertIn("python3 tools/build_rv1106.py", instructions)
            self.assertIn(f"boards/luckfox/pico-ultra-w/flash{suffix}.md", links)
            self.assertNotIn(".zip", rows[0])
            guide = (folder / f"flash{suffix}.md").read_text("utf-8")
            self.assertIn("python3 tools/build_rv1106.py", guide)
            self.assertIn("install.cmd check", guide)
            self.assertIn("--package", guide)
            self.assertIn("app.tar", guide)

    def test_ultra_w_official_sdk_archive_is_verified_and_scoped(self):
        import build_rv1106 as kit
        import io

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            archive = root / "sdk.tgz"
            data = sdk.load()
            entry = sdk.package(data, "rockchip-rv1103-linux")
            folder = entry["path"].split("/")[-1]
            with tarfile.open(archive, "w:gz") as stream:
                for name in ("lib/libTiRTC.a", "include/tirtc/tiRTC.h", "../escaped", "unrelated"):
                    item = tarfile.TarInfo(folder + "/" + name)
                    item.size = 3
                    stream.addfile(item, io.BytesIO(b"abc"))
            with patch.object(sdk, "fetch", return_value=archive):
                with self.assertRaises(sdk.SourceError):
                    kit.prepare_tirtc(root)
                self.assertFalse((root / "escaped").exists())
                with patch.object(sdk, "verify") as verify:
                    with self.assertRaisesRegex(ValueError, "TiRTC"):
                        kit.prepare_tirtc(root)
                    verify.assert_called_once()
            self.assertFalse((root / "escaped").exists())
            self.assertFalse((root / "unrelated").exists())

    def test_ultra_w_installer_reuses_the_exact_factory_files_only(self):
        root = ROOT / "port/linux/rv1106"
        spec = importlib.util.spec_from_file_location("pack_usb", root / "scripts/pack_usb.py")
        usb = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(usb)
        stock = (root / "config/ultra-w-250607.sha256").read_bytes()
        libs = usb.system_libraries(stock)
        self.assertEqual(len(libs), 14)
        self.assertNotIn("lib/libxt-peripherals.so", libs)
        name = "lib/librockit.so"
        source, digest = libs[name]
        self.assertEqual(source, "/oem/usr/lib/librockit.so")
        receipt = {"files": [{"file": name}, {"file": "bin/luckfox-tirtc", "sha256": "unchanged"}]}
        result = json.loads(usb.runtime_inventory(json.dumps(receipt), libs))
        self.assertEqual(result["files"][0]["sha256"], digest)
        self.assertEqual(result["files"][1], receipt["files"][1])
        with self.assertRaisesRegex(ValueError, "conflicting"):
            usb.system_libraries(stock + stock)
        with self.assertRaisesRegex(ValueError, "unreviewed"):
            usb.runtime_inventory('{"files":[{"file":"lib/libextra.so"}]}', libs)
        with self.assertRaisesRegex(ValueError, "libcurl"):
            usb.runtime_inventory('{"files":[{"file":"lib/libcurl.so.4","source_sha256":"bad"}]}', libs)

    def test_ultra_w_installer_omits_system_files_but_checks_final_payload(self):
        root = ROOT / "port/linux/rv1106"
        spec = importlib.util.spec_from_file_location("pack_usb", root / "scripts/pack_usb.py")
        usb = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(usb)
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp) / "source.tar"
            with tarfile.open(archive, "w") as package:
                for name in ("lib/librockit.so", "lib/libxt-peripherals.so", "config/config_aivqe.json"):
                    package.addfile(tarfile.TarInfo("test/" + name))
            stock = (root / "config/ultra-w-250607.sha256").read_bytes()
            vqe = "config/config_aivqe.json"
            output = usb.application(archive, "test", stock, b"notice", {vqe: ("", usb.sha(b""))})
            archive.write_bytes(output)
            with tarfile.open(archive) as package:
                names = package.getnames()
                sums = package.extractfile("test/SHA256SUMS").read().decode()
                self.assertIn("test/lib/libxt-peripherals.so", names)
                for path in ("lib/librockit.so", vqe):
                    self.assertNotIn("test/" + path, names)
                    self.assertIn("  " + path + "\n", sums)
                self.assertIn(usb.system_libraries(stock)["lib/librockit.so"][1], sums)
                self.assertIn("test/licenses/curl-COPYING.txt", names)

    def test_emmc_requires_matching_board_and_empty_factory_userdata(self):
        spec = importlib.util.spec_from_file_location(
            "pack_emmc", ROOT / "port/linux/rv1106/scripts/pack_emmc.py")
        image = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(image)
        layout = b"blkdevparts=mmcblk0:32K(env),512K@32K(idblock),256K(uboot),32M(boot),512M(oem),256M(userdata),6G(rootfs)\0"
        image.check_layout(layout, {"/lost+found"})
        for bad in (layout.replace(b"256M", b"128M"), layout.replace(b"mmcblk0", b"mmcblk1"),
                    layout.replace(b"6G(rootfs)", b"6G(rootfs),32M(extra)")):
            with self.assertRaises(ValueError):
                image.check_layout(bad, set())
        with self.assertRaisesRegex(ValueError, "userdata"):
            image.check_layout(layout, {"/lost+found", "/tirtc"})

    def test_emmc_preserves_other_features_and_rejects_unknown_overlays(self):
        spec = importlib.util.spec_from_file_location(
            "pack_emmc", ROOT / "port/linux/rv1106/scripts/pack_emmc.py")
        image = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(image)
        ini = b"[video]\nenable = 1\n[network.ntp]\nenable = 1\n[other]\nenable = 1\n"
        self.assertEqual(image.system_clock(ini), ini.replace(b"ntp]\nenable = 1", b"ntp]\nenable = 0"))
        with self.assertRaises(ValueError):
            image.system_clock(b"[other]\nenable = 1\n")
        dhcp = image.dhcp(b"hostname\ndenyinterfaces eth1\n")
        self.assertIn(b"denyinterfaces eth1 wlan0 usb0", dhcp)
        self.assertEqual(image.dhcp(dhcp), dhcp)
        with self.assertRaises(ValueError):
            image.quiet_boot(b"#!/bin/sh\nother_program\n")

    def test_emmc_never_overwrites_an_existing_delivery(self):
        tool = ROOT / "port/linux/rv1106/scripts/pack_emmc.py"
        with tempfile.TemporaryDirectory() as tmp:
            target = Path(tmp) / "kit"
            target.mkdir()
            marker = target / "update.img"
            marker.write_bytes(b"existing")
            result = subprocess.run([sys.executable, str(tool), "--sdk", tmp, "--package",
                                     str(Path(tmp) / "missing.tar"), "--output", str(target)],
                                    text=True, capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("already exists", result.stderr)
            self.assertEqual(marker.read_bytes(), b"existing")

    def test_rtc_uses_the_official_linux_artifact(self):
        catalog = sdk.load()
        pkg = sdk.package(catalog, "rockchip-rv1103-linux")
        self.assertEqual(pkg["chip"], "rv1103")  # Keep the real upstream target.
        self.assertNotIn("idf_versions", pkg)
        self.assertEqual(pkg["toolchain"], "arm-rockchip830-linux-uclibcgnueabihf")
        self.assertEqual(pkg["sha256"], "d1aa7e99abe66c3826e177ceb8f478afa1d77c964874e7d772f4d2d27098a62b")
        self.assertTrue(sdk.url(catalog, pkg).endswith("__v2.3.0__standard.tgz"))

    def test_linux_source_never_impersonates_an_idf_build(self):
        data = sdk.load()
        for bad in ({"idf_versions": ["6.0.3"]}, {"id": data["packages"][0]["id"]},
                    {"system": "ESP-IDF 6.0.3"}, {"chip": "esp32s3"}, {"toolchain": "gcc"},
                    {"path": "../../tar"}, {"sha256": "x" * 64}, {"abi": "glibc"}):
            sample = copy.deepcopy(data)
            sample["linux_packages"][0].update(bad)
            with self.subTest(bad=bad), self.assertRaises(sdk.SourceError):
                sdk.validate(sample)
        self.assertEqual(sdk.find(data, "rv1103", "6.0.3"), (None, None))
        for bad in ([], ["1.0"]):
            sample = copy.deepcopy(data)
            sample["packages"][0]["idf_versions"] = bad
            with self.assertRaises(sdk.SourceError):
                sdk.validate(sample)

    def test_public_build(self):
        found = boards.find_board(boards.load_boards(ROOT), "luckfox-pico-ultra-w")
        self.assertFalse(found.released)
        cmd, cwd = boards.build_command(ROOT, found, "default")
        self.assertEqual(cwd, ROOT)
        self.assertIn("tools/build_linux.py", cmd)
        self.assertIn(str(MANIFEST.resolve()), cmd)
        self.assertIn("products/companion/product.json", cmd)
        self.assertFalse((ROOT / "products/smart-terminal/product.json").exists())
        with self.assertRaises(boards.ManifestError):
            boards.build_command(ROOT, found, "not-a-variant")

    def test_real_board_is_not_a_virtual_host(self):
        board, profile = gen.validate(ROOT, MANIFEST, PRODUCT)
        self.assertEqual((board["platform"], board["target"]), ("linux", "rv1106"))
        self.assertNotIn("interaction", board)
        self.assertEqual(profile["interaction"]["layout"], "large")
        self.assertEqual(profile["interaction"]["profile"], "touch-full")
        self.assertEqual(set(profile["features"]), {"ai_talk", "wechat", "call", "live_view", "room", "video_call"})
        self.assertTrue({"NETWORK", "AUDIO_IN", "AUDIO_OUT", "DISPLAY", "TOUCH", "CAMERA"}
                        <= set(gen.product_needs(ROOT, board, profile)))
        self.assertEqual(gen.registered_platform("rv1106"), "linux")

    def test_unsupported_hardware_is_rejected_before_generation(self):
        found = boards.find_board(boards.load_boards(ROOT), "luckfox-pico-ultra-w")
        read = gen.read_json
        with tempfile.TemporaryDirectory() as folder:
            build = Path(folder) / "unused"
            for what in ("microphone", "speaker", "alternate", "override"):
                data = copy.deepcopy(found.data)
                if what in ("microphone", "speaker"):
                    data["peripherals"][what]["channels"] = 2 if what == "microphone" else 1
                else:
                    if what == "alternate":
                        data["variants"].append({"name": "extra", "default": False})
                    else:
                        data["variants"][0]["peripherals"] = data["peripherals"]
                    for variant in data["variants"]:
                        with self.subTest(variant=variant["name"]), self.assertRaises(boards.ManifestError):
                            boards.build_command(ROOT, boards.Board(MANIFEST, data), variant["name"])
                with self.subTest(what=what), patch.object(
                    gen, "read_json", lambda p: data if p.resolve() == MANIFEST.resolve() else read(p)
                ):
                    with self.assertRaises(gen.ConfigError):
                        build_linux.stage(MANIFEST, PRODUCT, build)
                    self.assertFalse(build.exists())

    def test_validation_images_do_not_include_application_bundles(self):
        registry = boards.load_boards(ROOT)
        found = boards.find_board(registry, "luckfox-pico-ultra-w")
        with patch.object(sys, "argv", ["package_validation_firmware.py"]), \
                patch.object(packages, "package_candidates", return_value=[]) as collect:
            self.assertEqual(packages.main(), 0)
            # History preservation still needs the full registry, including non-image boards.
            self.assertEqual(collect.call_args.args[1], registry)
            images = [b for b in registry if b.data["platform"] in ("esp-idf", "beken")]
            self.assertEqual(collect.call_args.args[2], images)
            self.assertNotIn(found, images)
            self.assertNotIn(boards.find_board(registry, "ace86s-baseboard-v3"), images)
        with patch.object(sys, "argv", ["package_validation_firmware.py", "--output", "unused"]), \
                patch.object(packages, "package_boards", return_value=[]) as export:
            self.assertEqual(packages.main(), 0)
            self.assertEqual([board for board, _ in export.call_args.args[1]], images)
        with tempfile.TemporaryDirectory() as folder:
            destination = Path(folder) / "unused"
            with self.assertRaisesRegex(ValueError, "build_linux.py"):
                packages.package_boards(ROOT, [(found, destination)], None)
            for extra in ([], ["--output", str(destination)]):
                result = subprocess.run([sys.executable, "tools/package_validation_firmware.py",
                                         "--board", found.id, *extra], cwd=ROOT, text=True, capture_output=True)
                self.assertEqual(result.returncode, 2)
                self.assertIn("tools/build_linux.py --package", result.stderr)
            self.assertFalse(destination.exists())

    def test_platform_resources_cannot_leak_into_other_targets(self):
        try:
            import jsonschema
        except ImportError:
            self.skipTest("jsonschema is not installed")
        schema = json.loads((ROOT / "boards/schema/board.schema.json").read_text(encoding="utf-8"))
        validator = jsonschema.Draft202012Validator(schema)
        base = json.loads(MANIFEST.read_text(encoding="utf-8"))
        validator.validate(base)
        # A platform schema describes shape. The board registry, independently,
        # owns the supported targets. The selected BSP pins its own SDK.
        alternate = {**base, "target": "other-soc", "sdk": {"name": "buildroot", "version": "2024.02.1"}}
        validator.validate(alternate)
        with self.assertRaises(boards.ManifestError):
            boards.validate_manifest(ROOT, MANIFEST, alternate, boards.load_interaction_profiles(ROOT),
                                     boards.load_layout_profiles(ROOT))
        validator.validate({**base, "status": "released"})
        for delta in ({"target": "rv1106\n"}, {"target": "rv1106\r\n"},
                      {"target": "esp32p4"}, {"platform": "esp-idf"}, {"status": "invalid"},
                      {"wiring": {}}, {"sdk": {**base["sdk"], "version": "latest"}},
                      {"resources": {**base["resources"], "flash_bytes": 32}},
                      {"resources": {"flash_bytes": None, "psram_bytes": None}}):
            with self.subTest(delta=delta), self.assertRaises(jsonschema.ValidationError):
                validator.validate({**base, **delta})
        for path in (ROOT / "boards").glob("*/*/board.json"):
            original = json.loads(path.read_text(encoding="utf-8"))
            if original["platform"] != "linux":
                with self.subTest(path=path), self.assertRaises(jsonschema.ValidationError):
                    validator.validate({**original, "resources": base["resources"]})

    def test_linux_lifecycle_and_kernel_network_route(self):
        base = json.loads(MANIFEST.read_bytes())
        self.assertEqual(base["status"], "bring-up")
        board = {**base, "coprocessors": {
            name: {"target": "example", "roles": ["wifi"], "transport": {"bus": "sdio"},
                   "firmware": {"stack": "custom-rpc", "provisioning": "manual"}}
            for name in ("aux", "radio")},
            "wiring": {"devices": {"network": {"driver": "hosted", "coprocessor": "radio"}}}}
        profiles = boards.load_interaction_profiles(ROOT), boards.load_layout_profiles(ROOT)
        try:
            import jsonschema
        except ImportError:
            pass  # Registry and generation checks below do not require jsonschema.
        else:
            validator = jsonschema.Draft202012Validator(json.loads((ROOT / "boards/schema/board.schema.json").read_bytes()))
            validator.validate(board)
            validator.validate({**base, "coprocessors": board["coprocessors"]})
            with self.assertRaises(jsonschema.ValidationError):
                validator.validate({**board, "wiring": {"p4": {}}})
        self.assertFalse(boards.validate_manifest(ROOT, MANIFEST, board, *profiles).released)
        with self.assertRaisesRegex(boards.ManifestError, "bring-up"):
            boards.validate_manifest(ROOT, MANIFEST, {**board, "status": "released"}, *profiles)
        # Logical routing must not send Linux through the GPIO generator.
        real_read = gen.read_json
        with patch.object(gen, "read_json", side_effect=lambda p: board if p == MANIFEST else real_read(p)):
            outputs = gen.render(ROOT, MANIFEST, PRODUCT)
        self.assertIn(b'set(XIAOTAI_COPROCESSOR_KEY "radio")', outputs[gen.CMAKE_NAME])
        self.assertIn("xiaotai_board_gen.c", outputs)
        broken = copy.deepcopy(board)
        broken["wiring"]["devices"]["network"]["coprocessor"] = "missing"
        for invalid in (broken, {**board, "wiring": {}}, {**board, "wiring": {"p4": {}}},
                        {**board, "status": "draft"}):
            with self.assertRaises(boards.ManifestError):
                boards.validate_manifest(ROOT, MANIFEST, invalid, *profiles)

    @unittest.skipUnless(sys.platform.startswith("linux"), "POSIX device checks")
    def test_stock_installer_board_checks(self):
        scripts = ROOT / "port/linux/rv1106/scripts"
        stock = (scripts / "install-stock.sh").read_text(encoding="utf-8")
        cmd = (scripts / "install.cmd").read_text(encoding="utf-8")
        # Exercise only the read-only admission prefix, never the staging or install commands.
        preflight = cmd.split('-d shell "', 1)[1].split(" && test ! -e", 1)[0]
        checks = stock.split("Root ADB required'\n", 1)[1].split('cd "$(dirname', 1)[0]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for model, chip, storage, valid in (
                ("Luckfox Pico Ultra", "rv1106g3", "MMC", True),
                ("Luckfox Pico Ultra W", "rv1106g3", "MMC", True),
                ("Luckfox Pico Ultra W extra", "rv1106g3", "MMC", False),
                ("Luckfox Pico", "rv1106g3", "MMC", False),
                ("Luckfox Pico Ultra", "rv1103", "MMC", False),
                ("Luckfox Pico Ultra W", "rv1106g3", "SD", False)
            ):
                (root / "model").write_bytes(model.encode() + b"\0")
                (root / "compatible").write_bytes(b"vendor,board\0rockchip," + chip.encode() + b"\0")
                (root / "type").write_text(storage + "\n", encoding="ascii")
                (root / "mounts").write_text("x /userdata ext4 rw\ny /oem ext4 rw\n", encoding="ascii")
                for script in (preflight, checks):
                    self.assertNotRegex(script, r"\b(mkdir|rm|mv|cp|install)\b")
                    script = script.replace("/proc/device-tree/", "./").replace("/proc/mounts", "./mounts")
                    script = script.replace("/sys/block/mmcblk0/device/type", "./type")
                    with self.subTest(model=model, chip=chip, storage=storage, check=script[:20]):
                        result = subprocess.run(["sh", "-ec", "fail() { exit 1; }\n" + script], cwd=root)
                        self.assertEqual(result.returncode == 0, valid)

    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux entry point")
    def test_encoder_rotation_validated_before_launch_and_config_probe(self):
        from test_s3_product_regressions import run_c
        linux = ROOT / "port/linux"
        text = (linux / "rv1106/av.c").read_text("utf-8")
        # Exercise the real parser and entry path without loading any OEM library.
        start = text.index("static int encoder_rotation(")
        end = text.index("\n}", text.index("static int video_portrait(", start)) + 2
        run_c(r"""
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "rv1106/program.c"

enum { ROTATION_0, ROTATION_90, ROTATION_180, ROTATION_270 };
""" + text[start:end] + r"""

static int calls, expected, probe;
static const xt_av_ops_t av = {.video_portrait = video_portrait};
const xt_av_ops_t *xt_port_av(void) { return &av; }
int xt_linux_attach(void) { return 0; }
int xt_linux_config_validate(const char *ca, const char *vqe) { return 0; }
int xt_linux_mac(const char *iface, char out[18]) { return 0; }
xiaotai_err_t xiaotai_clock_init(const xiaotai_clock_config_t *cfg) { return XIAOTAI_OK; }
bool xt_linux_quit(void) { return false; }
int xt_local_listen(xt_local_handler_t cb) { return 0; }
void xt_local_stop(void) {}
void xt_panel_touch_close(void) {}
int xt_local_reserve(const char *dir) { return 0; }
void xt_local_close(void) {}
int xt_boot_options(int argc, char **argv, xt_boot_t *opts) {
    opts->check = argc == 2 && !strcmp(argv[1], "--check-config");
    return -1;
}
int xt_boot_finish(xt_boot_t *opts, int status) { return status; }
static int start(const xiaotai_entry_options_t *options)
{
    ++calls;
    assert(options->probe == probe && options->portrait == expected);
    return 0;
}
int main(void)
{
    char *args[] = {"app", "--check-config", NULL};
    const char *angles[] = {"0", "90", "180", "270"};
    for (probe = 0; probe <= 1; ++probe) {
        assert(!setenv("LUCKFOX_VOIP_ENCODER_ROTATION", "45", 1));
        assert(xiaotai_port_launch(probe + 1, args, start) == 78);
        assert(calls == 0);
        for (int i = 0; i < 4; ++i) {
            expected = i % 2;
            assert(!setenv("LUCKFOX_VOIP_ENCODER_ROTATION", angles[i], 1));
            assert(!xiaotai_port_launch(probe + 1, args, start));
        }
        assert(calls == 4);
        calls = 0;
    }
    return 0;
}
""", include_dirs=[linux, linux / "include", ROOT / "port/include"], cflags=["-std=gnu11"])

    @unittest.skipUnless(sys.platform.startswith("linux"), "POSIX restore")
    def test_device_handoff_retains_recovery_until_confirmed(self):
        from test_s3_product_regressions import run_c
        text = (ROOT / "port/linux/rv1106/av.c").read_text("utf-8")
        # Replay the actual OEM confirmation loop. No SDK, process or hardware I/O.
        restore = text[text.index("static int finish_restore("):text.index("static int recover(void) {")]
        run_c(r"""
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>
#define RKIPC_EXECUTABLE "/unused"
#define RKIPC_IQ "/unused"
static struct { int rkipc_stopped, rkipc_pid; } g = {1, 9};
static int marker = 1, clear_error, started, seen, killed, confirmed;
static int lease_clear(void)
{
    if (clear_error) return -EIO;
    marker = 0;
    return 0;
}
static int find_rkipc(void) { return seen; }
static int validate_rkipc(int pid) { return pid == 99 && confirmed ? 0 : -EPERM; }
static int process_is_live(int pid) { assert(pid == 99); return 1; }
static int fake_fork(void) { started++; return 99; }
static int fake_kill(int pid, int sig) { assert(pid == 99 && sig == SIGKILL); killed++; return 0; }
#define fork fake_fork
#define kill fake_kill
#define waitpid(pid,status,flags) (pid)
#define usleep(duration) ((void)0)
""" + restore + r"""
int main(void)
{
    assert(restore_rkipc() == -EAGAIN && started == 1 && killed == 1);
    assert(g.rkipc_stopped && marker);
    assert(restore_rkipc() == -EAGAIN && started == 2 && killed == 2);
    seen = 99;
    assert(restore_rkipc() == -EPERM && g.rkipc_stopped && marker);
    confirmed = clear_error = 1;
    assert(restore_rkipc() == -EIO && g.rkipc_stopped && marker);
    clear_error = 0;
    assert(!restore_rkipc() && !g.rkipc_stopped && !marker);
    seen = 0;
    assert(!restore_rkipc() && started == 2);
    return 0;
}
""", cflags=["-std=gnu11"])
        # open_device already owns g.pcm exclusively. Re-entering the public
        # write wrapper here returns EAGAIN before the first physical sample.
        start = text[text.index("static int start_audio(void)"):text.index("static int start_isp(void)")]
        self.assertIn("write_pcm_locked(silence,", start)
        self.assertNotIn("write_pcm(silence,", start)

    def test_selected_bsp_checks_its_own_sdk_pin(self):
        real_read = gen.read_json
        base = real_read(MANIFEST)
        for changed in ({"version": "3" * 40}, {"name": "alternate-buildroot"}):
            draft = {**base, "sdk": {**base["sdk"], **changed}}
            with self.subTest(changed=changed), tempfile.TemporaryDirectory() as folder, patch.object(
                    gen, "read_json", side_effect=lambda p: draft if p == MANIFEST else real_read(p)):
                with self.assertRaisesRegex(gen.ConfigError, "SDK pinned"):
                    build_linux.stage(MANIFEST, PRODUCT, Path(folder) / "out")
                self.assertFalse((Path(folder) / "out").exists())

    def test_invalid_combinations(self):
        base = json.loads(MANIFEST.read_text(encoding="utf-8"))
        for delta in ({"sdk": {**base["sdk"], "version": "0" * 40}}, {"target": "linux"}, {"target": "esp32p4"}, {"schema_version": 1},
                      {"project_dir": "firmware/linux/xiaotai-linux-sample"},
                      {"status": "invalid"}, {"sdk": {"name": "anything", "version": "latest"}},
                      {"resources": {**base["resources"], "ddr_bytes": -1}},
                      {"peripherals": {k: v for k, v in base["peripherals"].items() if k != "microphone"}}):
            with self.subTest(delta=delta):
                test = copy.deepcopy(base)
                test.update(delta)
                with self.assertRaises(boards.ManifestError):
                    boards.validate_manifest(ROOT, MANIFEST, test, boards.load_interaction_profiles(ROOT),
                                             boards.load_layout_profiles(ROOT))

    @unittest.skipUnless(sys.platform.startswith("linux"), "BusyBox init script")
    def test_readiness_wait_survives_early_client_exit(self):
        script = (ROOT / "port/linux/rv1106/scripts/S95luckfox-tirtc").read_text()
        probe = script[script.index("bounded_status() ("):script.index("wait_local_ready() {")]
        # The board shell's builtin sleep can return early on the client's
        # SIGCHLD. Fail if polling falls back to that interruptible builtin.
        with tempfile.TemporaryDirectory() as home:
            bindir = Path(home) / "bin"
            bindir.mkdir()
            client = bindir / "tirtcctl"
            client.write_text("#!/bin/sh\necho ready\n")
            client.chmod(0o755)
            command = 'APP=$PWD\nsleep() { exit 63; }\n' + probe + '\nbounded_status\n'
            result = subprocess.run(["sh", "-c", command], cwd=home, capture_output=True,
                                    text=True, timeout=6)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout, "ready\n")

    @unittest.skipUnless(sys.platform.startswith("linux"), "POSIX installer")
    def test_first_install_retry_after_failure(self):
        script = (ROOT / "port/linux/rv1106/scripts/install-on-board.sh").read_text()
        # Exercise the actual directory/lock setup and error trap only.
        # No mounts, devices, service commands or root privileges are used.
        setup = script[script.index('if [ "$check_only" = 1 ]; then'):
                       script.index("for name in current previous; do")]
        env = """
set -eu
base=$PWD/application
check_only=0 release=demo init=/init dhcp_hook=/hook
safe_directory() { [ -d "$1" ]; }
check_space() { return "$space"; }
flock() { :; }
sync() { :; }
"""
        for mode in ("space", "validate", "existing", "concurrent"):
            with self.subTest(mode=mode), tempfile.TemporaryDirectory() as home:
                base = Path(home) / "application"
                if mode == "existing":
                    (base / "releases").mkdir(parents=True)
                    (base / "saved").write_text("preserve")
                extra = 'echo keep > "$base/releases/other"' if mode == "concurrent" else ":"
                rc = 12 if mode == "space" else 0
                trial = subprocess.run(["sh", "-c", f"space={rc}\n" + env + setup +
                                        f"\n{extra}\nphase=validate\nexit 78"], cwd=home,
                                       text=True, capture_output=True, timeout=5)
                self.assertEqual(trial.returncode, rc or 78, trial.stderr)
                if mode == "existing":
                    self.assertEqual((base / "saved").read_text(), "preserve")
                    self.assertTrue((base / "releases").is_dir())
                    self.assertTrue(list(base.glob("install-failed-demo.*.txt")))
                elif mode == "concurrent":
                    self.assertEqual((base / "releases/other").read_text(), "keep\n")
                else:
                    self.assertFalse(base.exists(), "leftovers would block first-install retry")

    @unittest.skipUnless(sys.platform.startswith("linux"), "POSIX installer")
    def test_install_space_before_staging(self):
        # Exercise only the space calculation. Never invoke an installation.
        src = (ROOT / "port/linux/rv1106/scripts/install-on-board.sh").read_text(encoding="utf-8")
        self.assertIn("--check-space", src)
        start = src.index("check_space() {")
        finish = src.index("\n}", start) + 2
        self.assertLess(src.index('check_space "$base"'), src.index('mkdir "$stage"'))
        self.assertLess(src.index('if [ "$check_only" = 1 ]'), src.index('then mkdir "$base"'))
        stubs = """
set -eu
source_dir=/app
init=/init
dhcp_hook=/hook
fail() { echo "$*" >&2; exit 1; }
du() { case "$2" in
    /app) echo "$size /app" ;;
    /init) echo "8 /init" ;;
    /hook) echo "4 /hook" ;;
    *) exit 12 ;;
esac; }
df() { printf 'Filesys 1024-blocks Used Available Capacity Mounted on\\n%s\\n' "$space"; }
"""
        # Paths are fixture tokens, not actual filesystem inputs.
        for size, free, good in [("21436", "14685", False), ("21436", "21447", False),
                                 ("21436", "21448", True), ("21436", "40000", True),
                                 ("21436", "unknown", False), ("?", "99999", False)]:
            probe = stubs + src[start:finish] + "\ncheck_space /target /init /hook\n"
            trial = subprocess.run(["sh", "-c", probe], text=True, capture_output=True,
                                   env={"space": "data 243631 219449 " + free + " 94% /target",
                                        "size": size}, timeout=5)
            self.assertEqual(trial.returncode == 0, good, (size, free, trial.stderr))
            if good:
                self.assertIn("required_kib=21448", trial.stdout)

    def test_deployment_receipt_binds_all_outputs(self):
        bsp = ROOT / "port/linux/rv1106"
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp)
            subprocess.run([sys.executable, "tools/build_linux.py", "--board", str(MANIFEST),
                            "--product", str(PRODUCT), "--out", str(out), "--generate-only"],
                           cwd=ROOT, check=True, capture_output=True)
            for name in ("luckfox-tirtc", "libxt-peripherals.so", "tirtc-supervisor"):
                (out / name).write_bytes(name.encode("ascii"))
            cmd = [sys.executable, str(bsp / "tools/receipt.py"), str(out),
                   str(out / "generated"), "xt-local", "0", "0", "1"]
            subprocess.run(cmd, cwd=ROOT, check=True)
            receipt = json.loads((out / "features.json").read_text(encoding="utf-8"))
            self.assertEqual(receipt["board"], "luckfox-pico-ultra-w")
            self.assertEqual(receipt["product"], "companion")
            self.assertFalse(receipt["wakeword"] or receipt["vision_rknn"])
            self.assertTrue(receipt["rga"])
            for name in ("luckfox-tirtc", "libxt-peripherals.so", "tirtc-supervisor"):
                self.assertEqual(receipt["inputs"][name], hashlib.sha256(name.encode("ascii")).hexdigest())
            cmd[-4] = "../bad"
            self.assertNotEqual(subprocess.run(cmd, cwd=ROOT, capture_output=True).returncode, 0)

    def test_system_ca_is_only_read_from_the_device(self):
        scripts = ROOT / "port/linux/rv1106/scripts"
        for path in (ROOT / "tools/build_rv1106.py", scripts / "pack_usb.py", scripts / "pack_emmc.py",
                     scripts / "install-stock.sh", scripts / "install.cmd"):
            body = path.read_text("utf-8")
            self.assertNotIn("XT_SYSTEM_CA", body)
            self.assertNotIn("system_ca import", body)
            if path.name in ("pack_usb.py", "install.cmd"):
                self.assertNotIn("ca-certificates.crt", body)
            if path.name == "install-stock.sh":
                self.assertNotRegex(body, r'(?m)^\s*(?:cp|rm|chown|chmod|mv)\s+.*(?:[$]ca|/etc/ssl)')
                self.assertLess(body.index('find "$ca"'), body.index("stage=$(mktemp"))
        self.assertFalse((scripts / "system_ca.py").exists())

    def test_system_ca_input_must_be_present_and_root_owned(self):
        import stat
        path = ROOT / "port/linux/rv1106/scripts/pack_emmc.py"
        spec = importlib.util.spec_from_file_location("pack_emmc", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        files = {path: (ino, stat.S_IFDIR | 0o755, 0, 0)
                 for ino, path in enumerate(("/etc/ssl", "/etc/ssl/certs"), 2)}
        crt = "/etc/ssl/certs/ca-certificates.crt"
        with patch.object(module, "catalog", return_value=files), patch.object(module, "debug") as read:
            with self.assertRaisesRegex(ValueError, "Provision"):
                module.check_system_ca("root")
            for mode, uid in ((stat.S_IFLNK, 0), (stat.S_IFREG | 0o666, 0), (stat.S_IFREG, 1005)):
                files[crt] = (10, mode, uid, 0)
                with self.assertRaisesRegex(ValueError, "Unsafe"):
                    module.check_system_ca("root")
            read.assert_not_called()
            files[crt] = (10, stat.S_IFREG | 0o644, 0, 0)
            for data in (b"", b"not a cert", KEY_MARKER + b"\ninvalid",
                         b"-----BEGIN CERTIFICATE-----\nbm90IGNlcnQ=\n-----END CERTIFICATE-----",
                         b"X" * 2000001):
                read.return_value = data
                with self.subTest(size=len(data)), self.assertRaises(ValueError):
                    module.check_system_ca("root")
                read.assert_called_with("root", "cat <10>")

    def test_system_ca_accepts_only_valid_ca_certificates(self):
        import ssl
        path = ROOT / "port/linux/rv1106/scripts/pack_emmc.py"
        spec = importlib.util.spec_from_file_location("pack_emmc", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        roots = ssl.create_default_context().get_ca_certs(binary_form=True)
        if not roots:
            self.skipTest("This host has no system CA for a positive test")
        data = ssl.DER_cert_to_PEM_cert(roots[0]).encode("ascii")
        module.validate_system_ca(data)
        for extra in (KEY_MARKER + b"\ninvalid", b"junk", b"\0"):
            with self.assertRaises(ValueError):
                module.validate_system_ca(data + extra)

    def test_application_cannot_replace_system_ca(self):
        path = ROOT / "port/linux/rv1106/tools/verify_package.py"
        spec = importlib.util.spec_from_file_location("verify_package", path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.check_trust_paths(module.REQUIRED)
        for item in ("config/trust/cacert.pem", "config/trust/provenance.json",
                     "etc/ca-certificates.crt", "config/client.KEY"):
            with self.subTest(item=item), self.assertRaisesRegex(ValueError, "trust material"):
                module.check_trust_paths({item: "0" * 64})

    def test_board_archive_rejects_unsafe_members_before_install(self):
        path = ROOT / "port/linux/rv1106/tools/verify_package.py"
        spec = importlib.util.spec_from_file_location("verify_linux_bundle", path)
        verify = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(verify)

        good = tarfile.TarInfo("test/bin/tirtcctl")
        good.type, good.linkname, good.mode = tarfile.SYMTYPE, "luckfox-tirtc", 0o777
        self.assertEqual(verify.member(good, "test"), "bin/tirtcctl")
        for name in ("/bin", "test/../x", "test/bin//y", "test/./bin", "wrong/lib", "test/x\\y"):
            with self.subTest(name=name), self.assertRaises(ValueError):
                verify.member(tarfile.TarInfo(name), "test")
        for key, value in (("linkname", "../../other"), ("type", tarfile.LNKTYPE), ("uid", 1),
                           ("name", "test/lib/link")):
            bad = copy.copy(good)
            setattr(bad, key, value)
            with self.subTest(key=key), self.assertRaises(ValueError):
                verify.member(bad, "test")
        for mode in (0o664, 0o4755, 0o777):
            bad = tarfile.TarInfo("test/bin/luckfox-tirtc")
            bad.mode = mode
            with self.assertRaises(ValueError):
                verify.member(bad, "test")

    def test_binary_origins_do_not_include_host_paths(self):
        path = ROOT / "port/linux/rv1106/tools/verify_package.py"
        spec = importlib.util.spec_from_file_location("verify_linux_bundle", path)
        verify = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(verify)
        with tempfile.TemporaryDirectory() as stage:
            binary = Path(stage) / "member"
            for name, path in (("bin/luckfox-tirtc", b"/home/build/lvgl/src/lv_disp.c"),
                               ("lib/libopus.so.0", b"/home/build/media/src/opus.c"),
                               ("lib/libxt-peripherals.so", b"/Users/dev/project/file.c"),
                               ("bin/tirtc-supervisor", b"C:\\Users\\dev\\src\\main.c"),
                               ("lib/libmosquitto.so.1", b"/build/workspace/mqtt.c")):
                with self.subTest(name=name):
                    binary.write_bytes(b"\0" * 1048574 + path + b"\0")
                    with self.assertRaisesRegex(ValueError, "build path"):
                        verify.check_origins(binary, name, (b"/build/workspace/",))
            binary.write_bytes(b"lvgl/src/lv_disp.c\0media/src/opus.c\0/userdata/tirtc/vision\0")
            verify.check_origins(binary, "bin/luckfox-tirtc", ())
            binary.write_bytes(b"unsafe\0" + KEY_MARKER + b"\0")
            with self.assertRaisesRegex(ValueError, "private key"):
                verify.check_origins(binary, "config/extra.txt", ())

    def test_wake_receipt_matches_the_embedded_pair_and_runtime(self):
        base = ROOT / "port/linux/rv1106/tools"
        spec = importlib.util.spec_from_file_location("verify_linux_bundle", base / "verify_package.py")
        verify = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(verify)
        profile = json.loads((ROOT / "core/media/sense/third_party/voicute-kws/wake_profiles.json").read_text(encoding="utf-8"))["voice-r2"]
        profile = {"name": "voice-r2", **profile}
        runtime = "provenance/kws-runtime-build.txt"
        files = {runtime: "1" * 64}
        files.update({"licenses/" + name: "2" * 64 for name in (
            "tflite-micro-APACHE-2.0.txt", "flatbuffers-APACHE-2.0.txt", "voicute-kws-MIT.txt",
            "kissfft-COPYING.txt", "kissfft-BSD-3-Clause.txt", "printf-MIT.txt", "kws-runtime-sources.txt")})
        active = {"wakeword": True, "wake_profile": profile, "wake_runtime_sha256": files[runtime]}
        inactive = {"wakeword": False, "wake_profile": None, "wake_runtime_sha256": None}
        verify.check_wake(active, files)
        verify.check_wake(inactive, {})
        for receipt, inputs in (
                (active, {}), (inactive, files), (dict(active, wakeword="yes"), files),
                (dict(active, wake_profile=dict(profile, output_zero=-70)), files),
                (dict(active, wake_profile=dict(profile, name="unknown")), files),
                (dict(active, wake_profile=None), files),
                (active, {**files, runtime: "0" * 64}),
                (active, {k: v for k, v in files.items() if not k.endswith("voicute-kws-MIT.txt")})):
            with self.subTest(receipt=receipt, files=inputs), self.assertRaises(ValueError):
                verify.check_wake(receipt, inputs)

    def test_wake_pair_is_selected_and_validated_before_compilation(self):
        with tempfile.TemporaryDirectory() as stage:
            out = Path(stage) / "build"
            wake = out / "generated/wake"
            command = [sys.executable, "tools/build_linux.py", "--board", str(MANIFEST),
                       "--product", str(PRODUCT), "--out", str(out), "--generate-only"]
            subprocess.run(command, cwd=ROOT, check=True, capture_output=True)
            self.assertFalse(wake.exists())
            subprocess.run(command + ["--kws-voice-r2"], cwd=ROOT, check=True, capture_output=True)
            fields = json.loads((wake / "profile.json").read_text(encoding="utf-8"))
            self.assertEqual(fields["name"], "voice-r2")
            self.assertEqual(fields["output_zero"], -78)
            self.assertEqual(fields["model_sha256"], "9a80e8806cce6c3c659a6da0278304819caf6f284afedc599e364d12bf52055e")
            self.assertIn("XT_WAKE_OUTPUT_ZERO (-78)", (wake / "xt_wake_profile.h").read_text())
            self.assertIn("kTensorData", (wake / "tensor_data.inc").read_text())
            filters = (wake / "mel_filterbank.h").read_bytes()
            self.assertEqual(hashlib.sha256(filters).hexdigest(),
                             "291e7bb78e396b257fc61a1e1a32c48013e143ca770cc05f22af2b7c726a811e")
            self.assertNotEqual(subprocess.run(command + ["--kws", "--kws-voice-r2"],
                                                cwd=ROOT, capture_output=True).returncode, 0)
            source = ROOT / "product/assets/models/nihaoxiaotai/nihaoxiaotai_v9.3_voice_r2_tflite"
            check = [sys.executable, str(ROOT / "tools/firmware/embed-kws-model.py")]
            for name in ("head.h", "nihaoxiaotai.tflite"):
                broken = Path(stage) / ("bad-" + name)
                broken.mkdir()
                for asset in ("head.h", "nihaoxiaotai.tflite"):
                    original = (source / asset).read_bytes()
                    (broken / asset).write_bytes(b"!" + original[1:] if name == asset else original)
                failed = subprocess.run([*check, "voice-r2", str(broken), str(broken / "out")],
                                        capture_output=True)
                self.assertNotEqual(failed.returncode, 0)
                self.assertIn(name, failed.stderr.decode())
                self.assertFalse((broken / "out").exists())
            # Legacy hashes remain mandatory on the old explicit model path.
            self.assertNotEqual(subprocess.run([*check, "legacy", str(source), str(out / "bad")],
                                                capture_output=True).returncode, 0)

    def test_generate_only_is_reproducible(self):
        with tempfile.TemporaryDirectory() as temp:
            out = Path(temp) / "stage"
            cmd = [sys.executable, "tools/build_linux.py", "--board", str(MANIFEST),
                   "--product", str(PRODUCT), "--out", str(out), "--generate-only"]
            for _ in range(2):
                subprocess.run(cmd, cwd=ROOT, check=True, capture_output=True)
            config = (out / "generated/xiaotai_product_config.h").read_text(encoding="utf-8")
            platform = (out / "generated/xiaotai_platform_config.h").read_text(encoding="utf-8")
            self.assertIn('XIAOTAI_BOARD_TARGET "rv1106"', platform)
            self.assertIn('XIAOTAI_BOARD_PLATFORM "linux"', platform)
            self.assertNotIn("PRODUCT", platform)
            self.assertNotIn("companion", platform)
            self.assertIn('"companion"', config)
            self.assertIn('"rv1106"', config)
            self.assertNotIn(str(ROOT.resolve()), config)
            self.assertIn("720", (out / "generated/xiaotai_board_gen.h").read_text(encoding="utf-8"))
            self.assertFalse((out / "luckfox-tirtc").exists())
            wiring = (out / "generated/xiaotai_board_gen.c").read_text(encoding="utf-8")
            self.assertIn("Generated by tools/generate_3_0_config.py.", wiring)
            self.assertEqual([line for line in wiring.splitlines() if line.startswith("#include")],
                             ['#include "xiaotai/board_ops.h"', '#include "chip_linux.h"',
                              '#include "managed_parts.h"'])
            self.assertIn("static xiaotai_chip_query_t s_query = xiaotai_chip_query;", wiring)
            self.assertIn(".ctx = &s_query,", wiring)
            self.assertNotIn("xiaotai_port_camera(", wiring)
            self.assertIn("xiaotai_board_selected", wiring)
            for getter in ("audio_input", "audio_output", "display", "touch", "camera", "network"):
                self.assertIn("." + getter + " =", wiring)
            self.assertFalse((MANIFEST.parent / "board.c").exists())
            self.assertNotIn(str(ROOT.resolve()), wiring)

    def test_network_only_board_does_not_link_stream_provider(self):
        board = {"id": "test-network", "model": "network", "target": "test", "capabilities": ["wifi"]}
        wiring = board_codegen.render_integrated(board, json.dumps).decode("ascii")
        self.assertEqual([line for line in wiring.splitlines() if line.startswith("#include")],
                         ['#include "xiaotai/board_ops.h"'])
        self.assertIn(".network = get_network", wiring)
        self.assertNotIn("xiaotai_chip_query", wiring)
        self.assertNotIn("xiaotai_managed_", wiring)


if __name__ == "__main__":
    unittest.main()
