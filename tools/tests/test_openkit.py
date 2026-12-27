# SPDX-License-Identifier: MIT
"""OpenKit hardware/product pairing and the shared 3.0 generator."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen
from firmware import board_registry as registry
from firmware import openkit
import build_openkit


PAIRS = (
    ("nt26f6d0-lite", "voice-keys", "ec718pm", 128, 64),
    ("nt26f6d0-pro", "voice-touch", "ec718pm", 320, 240),
    ("nt26f9d0-pro", "video-touch", "ec718hm", 320, 240),
)


def manifest(board):
    return ROOT / "boards" / "lierda" / board / "board.json"


def product(name):
    return ROOT / "products" / name / "product.json"


class OpenKitTest(unittest.TestCase):
    def test_openkit_checks_the_materialized_sources_including_inc(self):
        from firmware.openkit_project import check_transport

        with tempfile.TemporaryDirectory() as scratch:
            tree = Path(scratch)
            good = tree / "xt3/src/xt_terminal_session.c"
            good.parent.mkdir(parents=True)
            good.write_text('#include "tirtc/tiRTC.h"\n', encoding="utf-8")
            quoted = '/* TiRtcInit() */\nconst char *msg = "TiRtcStop";\n#define TIRTC_VIDEO_CAP_W 240\n'
            bad = tree / "terminal_session.inc"
            bad.write_text(quoted, encoding="utf-8")
            check_transport(tree, {good})
            for snippet in ('#include <tirtc/tiRTC.h>', '# include "tgtrp.h"',
                            'void run(void) { TiRtc\\\nStart(0, 0); }',
                            'tirtc_conn_t handle;', 'TIRTCFRAMEINFO frame;',
                            'int word = MAKE_CMDW(2, 3);', 'TGTRP_LOG_FLAG_STAT'):
                with self.subTest(snippet=snippet):
                    bad.write_text(quoted + snippet, encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "terminal_session.inc"):
                        check_transport(tree, {good})

    def test_overlay_rejects_private_hardware_and_reversed_resource_calls(self):
        from firmware.openkit_project import check_transport

        with tempfile.TemporaryDirectory() as scratch:
            tree = Path(scratch)
            bad = (
                ("ui/tirtc_video_draw.c", '# include "../port/tirtc_video_perf.h"'),
                ("ui/assets/frame.inc", '#include "../../resource_store/asset_io.h"'),
                ("ui/font/font.c", "int i = tirtc_asset_read_verified(0, 0, 0, 0, 0);"),
                ("src/ui/ui_controller.c", '#include "device_binding.h"'),
                ("src/ui/ui_controller.c", "void poll(void) { demo_net_time_get_state(); }"),
                ("recorder/page.c", '#include <liot_gpio.h>'),
                ("runtime/tirtc_runtime.c", "xiaotai_terminal_open(XT_AUDIO, XT_CALL);"),
                ("src/media/audio_device.c", "xiaotai_terminal_close(XT_AUDIO, id);"),
                ("video/tirtc_video.c", '#include "xiaotai/terminal/terminal.h"'),
                ("resource_store/assets.c", '#include "../ui/ui_face.h"'),
                ("src/drivers/key_input.c", '#include "ui_controller.h"'),
                ("src/hal/key_input.c", '#include "liot_gpio2.h"'),
                ("src/hal/ssd1306_display.c", "Liot_SetPinFunc(1, 1);"),
                ("src/drivers/oled.c", '#include "liot_lcd.h"'),
                ("keys/tirtc_keys.c", '#include "xiaotai/terminal/terminal_input.h"'),
                ("keys/tirtc_keys.c", "liot_trace(0);"),
                ("ui/overlay.c", '#include "openkit_mono.h"'),
                ("ui/overlay.c", "openkit_pads_read();"),
            )
            for name, snippet in bad:
                with self.subTest(name=name, snippet=snippet):
                    path = tree / name
                    path.parent.mkdir(parents=True, exist_ok=True)
                    path.write_text(f'/* {snippet} */\n', encoding="utf-8")
                    check_transport(tree, set())
                    path.write_text(snippet + "\n", encoding="utf-8")
                    with self.assertRaisesRegex(ValueError, "UI|owner|vendor code") as error:
                        check_transport(tree, set())
                    self.assertIn(str(path.relative_to(tree)), str(error.exception))
                    path.unlink()

    def test_view_resource_dimensions_do_not_import_storage(self):
        from firmware.openkit_project import _view_sizes

        keys = ("BACKGROUND", "FONT", "FONT_META", "FONT_DIGITS", "ICON_PHONE", "ICON_WECHAT", "FACE_DATA")
        with tempfile.TemporaryDirectory() as scratch:
            tree = Path(scratch)
            manifest = tree / "resource_store/asset_manifest.h"
            manifest.parent.mkdir()
            (tree / "ui").mkdir()
            definitions = [f"#define TIRTC_{key}_BYTES {n}U\n" for n, key in enumerate(keys, 1)]
            manifest.write_text("".join(definitions) + '#include "asset_io.h"\n'
                                "#define TIRTC_FONT_CRC32 123U\n", encoding="utf-8")
            _view_sizes(tree)
            output = (tree / "ui/view_sizes.h").read_text(encoding="utf-8")
            self.assertNotIn("asset_io", output)
            self.assertNotIn("CRC32", output)
            for n, key in enumerate(keys, 1):
                self.assertIn(f"#define XT_VIEW_{key}_BYTES {n}U\n", output)
            for extra in ("", definitions[0] * 2, "#define TIRTC_BACKGROUND_BYTES 0U\n"):
                manifest.write_text(extra + "".join(definitions[1:]), encoding="utf-8")
                with self.assertRaisesRegex(ValueError, "BACKGROUND"):
                    _view_sizes(tree)

    def test_cellular_is_a_network_without_wifi(self):
        self.assertTrue(gen.BoardFacts({"platform": "rtos", "capabilities": ["cellular"]}).network)
        self.assertFalse(gen.BoardFacts({"platform": "rtos", "capabilities": ["audio"]}).network)

    def test_incoming_ring_timeout_matches_shipped_products(self):
        from firmware.terminal_config import headers
        boards = registry.load_boards(ROOT)
        for name, selection, *_ in PAIRS:
            with self.subTest(name=name):
                board = registry.find_board(boards, name)
                generated = headers(ROOT, board, product(selection))
                self.assertNotIn("xiaotai_product_config.h", generated)
                cfg = generated["xiaotai_terminal_config.h"]
                self.assertRegex(cfg, rb"#define XIAOTAI_PRODUCT_RING_TIMEOUT_S +45\r?\n")

    def test_profiles(self):
        boards = registry.load_boards(ROOT)
        for name, selection, target, width, height in PAIRS:
            with self.subTest(board=name):
                board = registry.find_board(boards, name)
                self.assertEqual(board.manifest_path, manifest(name))
                self.assertEqual(board.project_dir, "firmware/openkit/app")
                info, chosen = gen.validate(ROOT, board.manifest_path, product(selection))
                self.assertEqual(info["target"], target)
                self.assertEqual(info["sdk"]["version"], "1.7.0")
                self.assertEqual(info["status"], "bring-up")
                panel = info["peripherals"]["display"]
                self.assertEqual((panel["width"], panel["height"]), (width, height))
                caps = set(info["capabilities"])
                self.assertIn("cellular", caps)
                self.assertNotIn("wifi", caps)
                self.assertEqual("touch" in caps, width == 320)
                needs = set(gen.product_needs(ROOT, info, chosen))
                self.assertLessEqual({"AUDIO_IN", "AUDIO_OUT", "KEY", "NETWORK", "DISPLAY"}, needs)
                self.assertEqual("TOUCH" in needs, width == 320)
                video = target == "ec718hm"
                self.assertEqual("CAMERA" in needs, video)
                self.assertEqual(chosen["interaction"]["profile"], "touch-full" if width == 320 else "display-key")
                self.assertEqual(chosen["interaction"]["layout"], "compact")
                expected = {"ai_talk", "call", "wechat", "room"}
                if video:
                    expected.update({"live_view", "video_call"})
                self.assertEqual(set(chosen["features"]), expected)
                files = gen.render(ROOT, board.manifest_path, product(selection))
                header = files["xiaotai_product_config.h"].decode()
                self.assertEqual(panel.get("full_ui_capable", False), width == 320)
                inconsistent = json.loads(json.dumps(info))
                inconsistent["peripherals"]["display"]["full_ui_capable"] = width != 320
                with self.assertRaisesRegex(registry.ManifestError, "display"):
                    openkit.validate_board(inconsistent)
                renderer = "lvgl" if width == 320 else "status"
                self.assertIn(f'set(XIAOTAI_UI_STACK "{renderer}")', files[gen.CMAKE_NAME].decode())
                self.assertIn("XIAOTAI_NEED_NETWORK", header)
                self.assertEqual("XIAOTAI_NEED_CAMERA" in header, video)
                self.assertRegex(header, rf"XIAOTAI_ENABLE_VIDEO_CALL\s+{int(video)}\b")
                self.assertIn(selection, header)

    def test_required_video_cannot_silently_become_voice(self):
        for name, *_ in PAIRS[:2]:
            with self.assertRaisesRegex(gen.ConfigError, "camera"):
                gen.validate(ROOT, manifest(name), product("video-touch"))

    def test_profile_defaults_and_invalid_timers(self):
        from firmware.terminal_config import validate_profile

        physical, profile = gen.validate(ROOT, manifest(PAIRS[0][0]), product(PAIRS[0][1]))
        # The registry permits omission of the default arbitration policy.
        profile["arbitration"] = {"ring_timeout_s": 45}
        validate_profile(physical, profile)
        for arbitration in (None, {}, {"ring_timeout_s": 0}, {"ring_timeout_s": 2147484}):
            candidate = dict(profile)
            if arbitration is None:
                del candidate["arbitration"]
            else:
                candidate["arbitration"] = arbitration
            with self.assertRaises(registry.ManifestError):
                validate_profile(physical, candidate)

    def test_git_inputs_do_not_reuse_callers_repository_or_index(self):
        from firmware.openkit_sources import git

        inherited = {"GIT_DIR": "other.git", "GIT_WORK_TREE": "other",
                     "GIT_INDEX_FILE": "other.index", "GIT_OBJECT_DIRECTORY": "other.objects"}
        with patch.dict(os.environ, inherited), patch.object(subprocess, "run") as launch:
            git(ROOT, "init", "--quiet")
            env = launch.call_args.kwargs["env"]
            self.assertFalse(set(inherited).intersection(env))
            self.assertEqual(env["GIT_NO_REPLACE_OBJECTS"], "1")

    def test_board_services_use_pinned_commit_even_in_a_different_repository(self):
        from firmware import openkit_sources as source

        with tempfile.TemporaryDirectory() as tmp, patch.dict(os.environ):
            os.environ.pop("XIAOTAI_LIERDA_SOURCE", None)
            root = Path(tmp)
            (root / ".git").mkdir()
            with patch.object(source, "git", return_value=b"commit\n") as invoke:
                self.assertEqual(source.source_checkout(root, root), root)
                self.assertEqual(invoke.call_count, 1)
            with patch.object(source, "git", return_value=b"missing\n") as invoke:
                local = source.source_checkout(root, root)
                self.assertEqual(local, root / "source")
                fetches = [c.args for c in invoke.call_args_list if c.args[1] == "fetch"]
                self.assertEqual(len(fetches), 1)
                self.assertEqual(fetches[0][-2:], ("origin", source.BASE))

    def test_partial_clone_retries_only_missing_inputs(self):
        from firmware import openkit_sources as source

        a, b = b"a" * 40, b"b" * 40
        requested = a + b"\n" + b + b"\n"
        missing = a + b" missing\n" + b + b" missing\n"
        partial = a + b" blob 1\n" + b + b" missing\n"
        failure = subprocess.CalledProcessError(1, ["git", "fetch"])
        with patch.object(source, "git", side_effect=[missing, failure, partial, b""]) as invoke:
            source.fetch_missing(ROOT, requested)
            calls = [c for c in invoke.call_args_list if c.args[1] == "fetch"]
            self.assertEqual([c.kwargs["stdin"] for c in calls], [requested, b + b"\n"])
        with patch.object(source, "git", side_effect=[missing, failure, missing, failure]):
            with self.assertRaises(subprocess.CalledProcessError):
                source.fetch_missing(ROOT, requested)
        with patch.object(source, "git", return_value=a + b" blob 1\n") as invoke:
            source.fetch_missing(ROOT, a + b"\n")
            invoke.assert_called_once_with(ROOT, "cat-file", "--batch-check", stdin=a + b"\n")

    def test_mismatched_inputs_fail_early(self):
        boards = registry.load_boards(ROOT)
        for name, selection, target, *_ in PAIRS:
            port = openkit.PORTS[name]
            board = registry.find_board(boards, name)
            self.assertEqual(openkit.select(ROOT, board, None), (port, Path("products", selection, "product.json")))
            for _, other, *_ in PAIRS:
                if other != selection:
                    with self.assertRaises(registry.ManifestError):
                        openkit.select(ROOT, board, product(other))
            for kwargs in ({"release": True}, {"factory_updater": Path("unused")}):
                with self.assertRaises(registry.ManifestError):
                    registry.build_command(ROOT, board, "default", **kwargs)
            if target == "ec718pm":
                with self.assertRaises(registry.ManifestError):
                    registry.build_command(ROOT, board, "default", tirtc_dir=Path("unused"))
            wrong = json.loads(board.manifest_path.read_text(encoding="utf-8"))
            wrong["resources"]["flash_bytes"] *= 2
            with self.assertRaises(registry.ManifestError):
                openkit.validate_board(wrong)
            wrong = json.loads(board.manifest_path.read_text(encoding="utf-8"))
            wrong["keys"][0]["software_readable"] = False
            with self.assertRaises(registry.ManifestError):
                openkit.validate_board(wrong)
            physical, chosen = gen.validate(ROOT, board.manifest_path, product(selection))
            chosen["applications"] = ["companion"]
            with patch.object(gen, "validate", return_value=(physical, chosen)):
                with self.assertRaises(registry.ManifestError):
                    openkit.select(ROOT, board, None)

    def test_build_lock_survives_competitor_and_is_released_on_exception(self):
        with tempfile.TemporaryDirectory() as directory:
            checkout = Path(directory) / "sdk"
            lock = Path(directory) / "sdk.openkit-lock"
            with self.assertRaises(RuntimeError):
                with build_openkit.exclusive(checkout):
                    with self.assertRaises(FileExistsError), build_openkit.exclusive(checkout):
                        self.fail("competing writer admitted")
                    self.assertEqual(lock.read_text(encoding="ascii"), str(os.getpid()))
                    raise RuntimeError("simulated build failure")
            self.assertFalse(lock.exists())

    def test_openkit_package_directories_follow_verified_profile(self):
        sdk = ROOT / "sdk"
        out = ROOT / "out"
        for variant in ("lite", "pro", "hm-pro"):
            with self.subTest(variant=variant), patch.object(subprocess, "check_output") as query:
                normal = sdk / build_openkit.KIT / "firmware" / variant
                self.assertEqual(build_openkit.package_paths(sdk, out, variant, {}), (normal, out))
                query.assert_not_called()
                env = {"TIRTC_PARTITION_LAYOUT": "custom.txt"}
                suffix = "_layout_0123456789abcdef"
                query.return_value = json.dumps({"suffix": suffix}).encode()
                paths = build_openkit.package_paths(sdk, out, variant, env)
                self.assertEqual(paths, (normal.with_name(variant + suffix), out / (variant + suffix)))
                self.assertEqual(query.call_args.args[0][-4:],
                                 ["openkit", variant, "--partition-layout", "custom.txt"])
                self.assertEqual(query.call_args.kwargs["cwd"], sdk)
        with patch.object(subprocess, "check_output") as query:
            env = {"TIRTC_BASE_PROFILE": "f6d-d-20261207"}
            query.return_value = b'{"suffix":"_f6d_d_20261207"}'
            paths = build_openkit.package_paths(sdk, out, "lite", env)
            self.assertEqual(paths[1], out / "lite_f6d_d_20261207")
            self.assertEqual(query.call_args.args[0][-2:], ["f6d-d-20261207", "lite"])
            for suffix in ("", "_bad/../name", "_bad\\name"):
                query.return_value = json.dumps({"suffix": suffix}).encode()
                with self.assertRaises(ValueError):
                    build_openkit.package_paths(sdk, out, "lite", env)

    def test_publish_preserves_other_images_and_rejects_a_bad_manifest(self):
        with tempfile.TemporaryDirectory() as directory:
            work = Path(directory)
            out = work / "out"
            checksum = work / "SHA256SUMS.txt"

            def image(kind, payload):
                file = work / ("2026_12_01_00_00_00_" + kind + ".binpkg")
                file.write_bytes(payload)
                digest = hashlib.sha256(payload).hexdigest()
                checksum.write_text(f"{digest}  {file.name}\n", encoding="ascii")
                return file

            lite = image("lite", b"first")
            build_openkit.publish(lite, out)
            pro = image("pro", b"second")
            self.assertEqual(set(build_openkit.packages(work, "pro")), {pro})
            build_openkit.publish(pro, out)
            manifest = out / checksum.name
            before = manifest.read_bytes()
            self.assertIn(lite.name.encode(), before)
            self.assertIn(pro.name.encode(), before)
            pro.write_bytes(b"damaged")
            with self.assertRaises(ValueError):
                build_openkit.publish(pro, out)
            self.assertEqual(manifest.read_bytes(), before)
            self.assertEqual((out / pro.name).read_bytes(), b"second")
            collision = image("pro", b"conflict")
            with self.assertRaises(ValueError):
                build_openkit.publish(collision, out)
            self.assertEqual((out / pro.name).read_bytes(), b"second")
            manifest.write_bytes(b"unrelated\n")
            with self.assertRaises(ValueError):
                build_openkit.publish(image("hm_pro", b"third"), out)
            self.assertEqual(manifest.read_bytes(), b"unrelated\n")

    def test_all_preview_keeps_existing_targets_and_linux_last(self):
        boards = registry.load_boards(ROOT)
        order = [b.id for b in boards if b.data["platform"] not in ("linux", "openkit")]
        order += [b.id for b in boards if b.data["platform"] == "linux"]
        result = subprocess.run([sys.executable, "tools/build.py", "--all", "--dry-run"],
                                cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual([line[7:] for line in result.stdout.splitlines() if line.startswith("board: ")], order)

    def test_all_does_not_require_the_optional_windows_sdk(self):
        import build

        boards = registry.load_boards(ROOT)
        linux = [b for b in boards if b.data["platform"] == "linux"]
        cellular = [b for b in boards if b.data["platform"] == "openkit"]
        self.assertTrue(linux)
        self.assertEqual(len(cellular), 3)
        for host in ("win32", "linux"):
            with self.subTest(host=host), \
                 patch.dict(os.environ, XIAOTAI_BUILD_PROFILE="debug"), \
                 patch.object(sys, "argv", ["build.py", "--all"]), \
                 patch.object(build.sys, "platform", host), \
                 patch.object(build, "load_boards", return_value=cellular + linux), \
                 patch.object(build, "print_build", return_value=(["build"], ROOT)) as plan, \
                 patch.object(build.subprocess, "run", return_value=subprocess.CompletedProcess([], 0)) as run, \
                 patch("builtins.print"):
                self.assertEqual(build.main(), 0)
                self.assertEqual([call.args[1] for call in plan.call_args_list], linux)
                self.assertEqual(run.call_count, len(linux))

    def test_validation_batch_keeps_only_existing_image_targets(self):
        import package_validation_firmware as packages

        with patch.object(sys, "argv", ["package_validation_firmware.py"]), \
                patch.object(packages, "package_candidates", return_value=[]) as package:
            self.assertEqual(packages.main(), 0)
        package.assert_called_once()
        _, boards, selected, _ = package.call_args.args
        self.assertEqual(selected, [b for b in boards if b.data["platform"] in ("esp-idf", "beken")])

    def test_validation_packager_rejects_openkit_before_writing(self):
        import io
        import package_validation_firmware as packages

        boards = registry.load_boards(ROOT)
        with tempfile.TemporaryDirectory() as tmp:
            for name, *_ in PAIRS:
                with self.subTest(name=name):
                    board = registry.find_board(boards, name)
                    out = Path(tmp) / name
                    hint = f"tools/build.py --board {name}"
                    with self.assertRaisesRegex(ValueError, hint):
                        packages.package_boards(ROOT, [(board, out)], None)
                    self.assertFalse(out.exists())
                    argv = ["package_validation_firmware.py", "--board", name, "--output", str(out)]
                    with patch.object(sys, "argv", argv), patch.object(sys, "stderr", io.StringIO()) as err:
                        with self.assertRaises(SystemExit) as error:
                            packages.main()
                    self.assertEqual(error.exception.code, 2)
                    self.assertIn(hint, err.getvalue())
                    self.assertFalse(out.exists())

    def test_release_batch_skips_local_images(self):
        import build

        boards = registry.load_boards(ROOT)
        selected = [b for b in boards if b.data["platform"] == "openkit"]
        self.assertEqual(len(selected), 3)
        for switches, profile in ((["--release"], "debug"), ([], "release")):
            with self.subTest(profile=profile), patch.dict(os.environ, XIAOTAI_BUILD_PROFILE=profile), \
                 patch.object(sys, "argv", ["build.py", "--all", *switches]), \
                 patch.object(build, "load_boards", return_value=selected), \
                 patch.object(build, "print_build") as dispatch:
                self.assertEqual(build.main(), 0)
                dispatch.assert_not_called()

    def test_direct_entry_rejects_release_profile_before_preparing_sdk(self):
        with patch.dict(os.environ, XIAOTAI_BUILD_PROFILE="release"), \
             patch.object(sys, "argv", ["build_openkit.py", "--board", PAIRS[0][0]]), \
             patch.object(build_openkit, "exclusive", side_effect=ValueError("attempted SDK setup")) as lock, \
             patch("builtins.print") as output:
            self.assertEqual(build_openkit.main(), 1)
            self.assertIn("release", str(output.call_args))
            lock.assert_not_called()

    def test_non_windows_batch_does_not_attempt_vendor_packaging(self):
        import build

        selected = [b for b in registry.load_boards(ROOT) if b.data["platform"] == "openkit"]
        with patch.dict(os.environ, XIAOTAI_BUILD_PROFILE="debug"), \
             patch.object(sys, "argv", ["build.py", "--all"]), \
             patch.object(build, "load_boards", return_value=selected), \
             patch.object(build, "print_build") as dispatch, \
             patch.object(build.sys, "platform", "linux"):
            self.assertEqual(build.main(), 0)
            dispatch.assert_not_called()

    def test_dry_run_needs_no_vendor_sdk(self):
        with tempfile.TemporaryDirectory() as dest:
            for name, selection, *_ in PAIRS:
                with self.subTest(board=name):
                    result = subprocess.run(
                        [sys.executable, "tools/build.py", "--board", name, "--out", dest, "--dry-run"],
                        cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace")
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn("openkit", result.stdout)
                    self.assertIn(selection, result.stdout)
                    self.assertFalse(list(Path(dest).iterdir()))


if __name__ == "__main__":
    unittest.main()
