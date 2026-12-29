"""Verify P4 shared app keeps TiRTC integration isolated inside net/rtc/tirtc,
auto-detects/guards TiRTC in tools/build.py & tools/build_3_0.py, and hardens
4.3C MIPI-CSI/DSI DW-GDMA Core-0 interrupt affinity."""
import contextlib
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import build as build_dispatcher  # noqa: E402
import build_3_0  # noqa: E402
from firmware import board_registry  # noqa: E402


def _make_fake_tirtc(directory: Path) -> Path:
    (directory / "lib").mkdir(parents=True, exist_ok=True)
    (directory / "include/tirtc").mkdir(parents=True, exist_ok=True)
    (directory / "lib/libTiRTC.a").write_bytes(b"!<arch>\n")
    (directory / "include/tirtc/tiRTC.h").write_text("/* fake */\n", encoding="ascii")
    (directory / "include/tirtc/basedef.h").write_text("/* fake */\n", encoding="ascii")
    return directory


class P4TiRtcStackTest(unittest.TestCase):
    def test_tirtc_backend_is_isolated_and_legacy_43c_removed(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        app_cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn("xiaotai_rtc_tirtc", app_cmake)
        self.assertTrue((ROOT / "net/rtc/tirtc").is_dir())

    def test_tirtc_autodetect_priority_and_invalid_path_rejected(self):
        from firmware import tirtc_policy

        board_43c = json.loads(
            (ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text(encoding="utf-8")
        )
        with tempfile.TemporaryDirectory() as tmp:
            fake_root = Path(tmp) / "repo"
            (fake_root / "net/rtc").mkdir(parents=True)
            shutil.copyfile(ROOT / "net/rtc/sources.json", fake_root / "net/rtc/sources.json")
            auto_dir = _make_fake_tirtc(fake_root / "tirtc-sdk/esp32p4-idf6.1")
            env_dir = _make_fake_tirtc(Path(tmp) / "env-tirtc")
            cli_dir = _make_fake_tirtc(Path(tmp) / "cli-tirtc")
            empty_dir = Path(tmp) / "empty-dir"
            empty_dir.mkdir()

            # 1. Auto-detects tirtc-sdk/<entry> when neither CLI nor env is set.
            sdk, entry, source = tirtc_policy.resolve_tirtc_dir(fake_root, board_43c, env={})
            self.assertEqual(sdk, auto_dir.resolve())
            self.assertEqual(entry["id"], "esp32p4-idf6.1")
            self.assertEqual(source, "auto")

            # 2. XIAOTAI_TIRTC_DIR overrides auto-detect.
            sdk, _, source = tirtc_policy.resolve_tirtc_dir(
                fake_root, board_43c, env={"XIAOTAI_TIRTC_DIR": str(env_dir)}
            )
            self.assertEqual(sdk, env_dir.resolve())
            self.assertEqual(source, "env")

            # 3. Explicit --tirtc-dir overrides both env and auto-detect.
            sdk, _, source = tirtc_policy.resolve_tirtc_dir(
                fake_root, board_43c, cli_tirtc_dir=str(cli_dir),
                env={"XIAOTAI_TIRTC_DIR": str(env_dir)},
            )
            self.assertEqual(sdk, cli_dir.resolve())
            self.assertEqual(source, "cli")

            # 4. Explicit empty --tirtc-dir "" disables auto-detect and env.
            sdk, entry, source = tirtc_policy.resolve_tirtc_dir(
                fake_root, board_43c, cli_tirtc_dir="",
                env={"XIAOTAI_TIRTC_DIR": str(env_dir)},
            )
            self.assertIsNone(sdk)
            self.assertEqual(entry["id"], "esp32p4-idf6.1")
            self.assertEqual(source, "disabled")

            # 5. Nonexistent or incomplete explicit --tirtc-dir raises ValueError with fetch command.
            with self.assertRaisesRegex(ValueError, "tirtc_sources.py fetch esp32p4-idf6.1"):
                tirtc_policy.resolve_tirtc_dir(
                    fake_root, board_43c, cli_tirtc_dir=str(Path(tmp) / "does-not-exist"), env={}
                )
            with self.assertRaisesRegex(ValueError, "lib/libTiRTC.a"):
                tirtc_policy.resolve_tirtc_dir(
                    fake_root, board_43c, cli_tirtc_dir=str(empty_dir), env={}
                )

    def test_tirtc_missing_guard_release_blocks_dev_warns_and_non_rtc_silent(self):
        from firmware import tirtc_policy

        board_43c = json.loads(
            (ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json").read_text(encoding="utf-8")
        )
        entry = tirtc_policy.find_tirtc_component(ROOT, "esp32p4", "6.1.1")
        self.assertIsNotNone(entry)
        self.assertEqual(entry["id"], "esp32p4-idf6.1")

        # Control-only P2P still uses the same transport without a camera.
        for feature in ("ai_talk", "call", "live_view", "remote_control", "room"):
            with self.subTest(feature=feature):
                product = {"id": "test-rtc", "features": [feature]}
                with self.assertRaisesRegex(ValueError, "python3 tools/tirtc_sources.py fetch esp32p4-idf6.1"):
                    tirtc_policy.check_tirtc_policy(board_43c, product, None, entry, release=True)

                buf = io.StringIO()
                missing = tirtc_policy.check_tirtc_policy(
                    board_43c, product, None, entry, release=False, warn_stream=buf
                )
                self.assertEqual(missing, [feature])
                self.assertIn("WARNING:", buf.getvalue())
                self.assertIn("python3 tools/tirtc_sources.py fetch esp32p4-idf6.1", buf.getvalue())

        # Product with NO RTC features: silent in both release and dev modes.
        no_rtc_product = {"id": "kiosk", "features": []}
        buf = io.StringIO()
        self.assertEqual(
            tirtc_policy.check_tirtc_policy(board_43c, no_rtc_product, None, entry, release=True, warn_stream=buf),
            [],
        )
        self.assertEqual(
            tirtc_policy.check_tirtc_policy(board_43c, no_rtc_product, None, entry, release=False, warn_stream=buf),
            [],
        )
        self.assertEqual(buf.getvalue(), "")

        # BK7258 uses vendored TiRTC and esp32c5 has no component entry: neither triggers false guard.
        bk_board = json.loads((ROOT / "boards/lckfb/bk7258/board.json").read_text(encoding="utf-8"))
        c5_board = json.loads((ROOT / "boards/xmini/c3-v3/board.json").read_text(encoding="utf-8"))
        c5_board["target"] = "esp32c5"
        self.assertIsNone(tirtc_policy.find_tirtc_component(ROOT, "esp32c5", "6.1"))
        for other_board in (bk_board, c5_board):
            buf = io.StringIO()
            self.assertEqual(
                tirtc_policy.check_tirtc_policy(
                    other_board, {"id": "companion", "features": ["ai_talk", "call"]}, None, None,
                    release=True, warn_stream=buf,
                ),
                [],
            )
            self.assertEqual(buf.getvalue(), "")

    def test_build_py_autodetect_forwards_tirtc_dir_and_prunes_stale_sdkconfig(self):
        from firmware import tirtc_policy

        with tempfile.TemporaryDirectory() as tmp:
            tirtc_sdk = _make_fake_tirtc(Path(tmp) / "tirtc-sdk/esp32p4-idf6.1")
            board_43c = board_registry.find_board(
                board_registry.load_boards(ROOT), "waveshare-esp32p4-touch-lcd-43c-v10"
            )
            out_dir = Path(tmp) / "out"
            args = SimpleNamespace(
                list_boards=False, validate=False, all=False,
                board=board_43c.id, variant=None, product=None,
                out=out_dir, factory_updater=None, tirtc_dir=None,
                release=False, dry_run=False, keep_going=False,
            )
            seen = {}

            def fake_run(cmd, cwd=None, check=False, env=None):
                seen["cmd"] = cmd
                seen["cwd"] = cwd
                seen["env"] = env
                return SimpleNamespace(returncode=0)

            with mock.patch.dict(os.environ, {"IDF_PATH": "/opt/esp-idf"}, clear=False), \
                 mock.patch.object(build_dispatcher, "parse_args", return_value=args), \
                 mock.patch.object(
                     tirtc_policy, "resolve_tirtc_dir",
                     return_value=(tirtc_sdk.resolve(), {"id": "esp32p4-idf6.1"}, "auto"),
                 ), \
                 mock.patch.object(build_dispatcher.subprocess, "run", side_effect=fake_run), \
                 mock.patch("builtins.print"):
                self.assertEqual(build_dispatcher.main(), 0)
            self.assertIn("--tirtc-dir", seen["cmd"])
            self.assertIn(str(tirtc_sdk.resolve()), seen["cmd"])

            # Verify stale sdkconfig pruning when switching non-TiRTC (100Hz) -> TiRTC (1000Hz).
            proj = Path(tmp) / "proj"
            proj.mkdir()
            (proj / "sdkconfig.tirtc").write_text(
                "CONFIG_FREERTOS_HZ=1000\nCONFIG_LIBC_NEWLIB=y\n# CONFIG_LIBC_PICOLIBC is not set\n",
                encoding="ascii",
            )
            (proj / "sdkconfig").write_text(
                "CONFIG_FREERTOS_HZ=100\nCONFIG_LIBC_PICOLIBC=y\n",
                encoding="ascii",
            )
            self.assertTrue(tirtc_policy.prune_stale_tirtc_sdkconfig(proj, tirtc_sdk))
            self.assertFalse((proj / "sdkconfig").exists())

            # Up-to-date sdkconfig is NOT removed.
            (proj / "sdkconfig").write_text(
                "CONFIG_FREERTOS_HZ=1000\nCONFIG_LIBC_NEWLIB=y\n# CONFIG_LIBC_PICOLIBC is not set\n",
                encoding="ascii",
            )
            self.assertFalse(tirtc_policy.prune_stale_tirtc_sdkconfig(proj, tirtc_sdk))
            self.assertTrue((proj / "sdkconfig").exists())

    def test_build_3_0_autodetects_tirtc_and_merges_sdkconfig_tirtc(self):
        manifest = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        with tempfile.TemporaryDirectory() as tmp:
            fake_idf = Path(tmp) / "idf"
            (fake_idf / "tools").mkdir(parents=True)
            (fake_idf / "tools/idf.py").touch()
            fake_sdk = _make_fake_tirtc(Path(tmp) / "auto-sdk/esp32p4-idf6.1")
            out_dir = Path(tmp) / "staged"
            argv = [
                "build_3_0.py", "--board", str(manifest), "--product", str(product),
                "--out", str(out_dir),
            ]

            def compile_fixture(*args, **kwargs):
                # A successful IDF call now leaves inputs for the build receipt.
                project, build = out_dir / "project", out_dir / "build"
                (build / "partition_table").mkdir(parents=True)
                (build / "bootloader").mkdir()
                (project / "sdkconfig").write_bytes((project / "sdkconfig.tirtc").read_bytes())
                files = {"0x2000": "bootloader/bootloader.bin", "0x8000": "partition_table/partition-table.bin",
                         "0xd000": "ota_data_ota0_initial.bin", "0x200000": "xiaotai_app.bin"}
                for name in (*files.values(), "xiaotai_app.elf"):
                    (build / name).write_bytes(b"fixture")
                flash = {"flash_files": files, "extra_esptool_args": {"chip": "esp32p4"}}
                for role, addr in (("bootloader", "0x2000"), ("partition-table", "0x8000"),
                                   ("otadata", "0xd000"), ("app", "0x200000")):
                    flash[role] = {"offset": addr, "file": files[addr]}
                (build / "flash_args").write_text("".join(f"{k} {v}\n" for k, v in files.items()), encoding="utf-8")
                (build / "flasher_args.json").write_text(json.dumps(flash), encoding="utf-8")
                (build / "project_description.json").write_text(json.dumps({
                    "project_path": str(project), "build_dir": str(build), "target": "esp32p4",
                    "app_bin": "xiaotai_app.bin", "app_elf": "xiaotai_app.elf",
                    "project_version": build_3_0.gen.firmware_version(ROOT)[0], "git_revision": "v6.1.1",
                }), encoding="utf-8")
                return 0

            with mock.patch.dict(os.environ, {"IDF_PATH": str(fake_idf)}, clear=False), \
                 mock.patch.object(sys, "argv", argv), \
                 mock.patch.object(
                     build_3_0.tirtc_policy, "resolve_tirtc_dir",
                     return_value=(fake_sdk.resolve(), {"id": "esp32p4-idf6.1"}, "auto"),
                 ), \
                 mock.patch.object(build_3_0.subprocess, "call", side_effect=compile_fixture) as call:
                self.assertEqual(build_3_0.main(), 0)
                if (ROOT / ".git").exists():
                    receipt = json.loads((out_dir / "build/xiaotai_build_receipt.json").read_bytes())
                    self.assertEqual(receipt["board_id"], "waveshare-esp32p4-touch-lcd-43c-v10")
                    self.assertEqual(receipt["chip"], "esp32p4")
                    self.assertIn("build/ota_data_ota0_initial.bin", receipt["files"])
                cmd = call.call_args.args[0]
                self.assertIn("-DXIAOTAI_TIRTC_DIR=" + fake_sdk.resolve().as_posix(), cmd)
                self.assertTrue((out_dir / "project/sdkconfig.tirtc").is_file())
                self.assertIn(
                    "CONFIG_FREERTOS_HZ=1000",
                    (out_dir / "project/sdkconfig.tirtc").read_text(encoding="ascii"),
                )

    def test_build_3_0_release_blocks_missing_tirtc_with_fetch_hint(self):
        manifest = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        with tempfile.TemporaryDirectory() as tmp:
            updater = Path(tmp) / "c6-updater.img"
            updater.write_bytes(b"UPDATER" * 8)
            out_dir = Path(tmp) / "blocked"
            with self.assertRaisesRegex(
                build_3_0.gen.ConfigError, "python3 tools/tirtc_sources.py fetch esp32p4-idf6.1"
            ):
                build_3_0.stage(manifest, product, out_dir, None, factory_updater=updater, release=True)
            self.assertFalse(out_dir.exists())

    def test_43c_mipi_csi_dsi_dw_gdma_core0_affinity_hardening(self):
        camera_csi = (ROOT / "port/esp-idf/camera_csi.c").read_text(encoding="utf-8")
        dsi_idf = (ROOT / "port/esp-idf/dsi_idf.c").read_text(encoding="utf-8")
        self.assertNotIn("no other user (a MIPI DSI", camera_csi)
        self.assertIn('#include "xiaotai/port/os.h"', camera_csi)
        self.assertIn(".core = 0", camera_csi)
        self.assertIn("VIDIOC_STREAMON", camera_csi)
        self.assertIn("esp_lcd_new_panel_dpi", dsi_idf)
        self.assertIn(".core = 0", dsi_idf)

    def test_build_py_cli_tirtc_dir_and_release_env_guard(self):
        board_43c = "waveshare-esp32p4-touch-lcd-43c-v10"
        with tempfile.TemporaryDirectory() as tmp:
            fake_sdk = _make_fake_tirtc(Path(tmp) / "custom-tirtc")
            updater = Path(tmp) / "c6-updater.img"
            updater.write_bytes(b"UPDATER" * 8)

            # Valid --tirtc-dir works in --dry-run and appears in printed command.
            res = subprocess.run(
                [
                    sys.executable, str(ROOT / "tools/build.py"),
                    "--board", board_43c,
                    "--tirtc-dir", str(fake_sdk),
                    "--dry-run",
                ],
                capture_output=True, encoding="utf-8", check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            self.assertIn("--tirtc-dir", res.stdout)
            self.assertIn(str(fake_sdk.resolve()), res.stdout)

            # Invalid --tirtc-dir is rejected with fetch hint.
            bad = subprocess.run(
                [
                    sys.executable, str(ROOT / "tools/build.py"),
                    "--board", board_43c,
                    "--tirtc-dir", str(Path(tmp) / "missing-sdk"),
                    "--dry-run",
                ],
                capture_output=True, encoding="utf-8", check=False,
            )
            self.assertEqual(bad.returncode, 2)
            self.assertIn("tirtc_sources.py fetch esp32p4-idf6.1", bad.stderr)

            # XIAOTAI_BUILD_PROFILE=release with --tirtc-dir "" (missing TiRTC) blocks even with --factory-updater.
            env = {**os.environ, "XIAOTAI_BUILD_PROFILE": "release"}
            env.pop("XIAOTAI_TIRTC_DIR", None)
            blocked = subprocess.run(
                [
                    sys.executable, str(ROOT / "tools/build.py"),
                    "--board", board_43c,
                    "--factory-updater", str(updater),
                    "--tirtc-dir", "",
                    "--dry-run",
                ],
                capture_output=True, encoding="utf-8", env=env, check=False,
            )
            self.assertEqual(blocked.returncode, 2)
            self.assertIn("python3 tools/tirtc_sources.py fetch esp32p4-idf6.1", blocked.stderr)

    def test_app_cmakelists_removes_stale_non_tirtc_sdkconfig(self):
        app_cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.tirtc")', app_cmake)
        self.assertIn("removing stale sdkconfig to apply sdkconfig.tirtc", app_cmake)
        self.assertIn('file(REMOVE "${CMAKE_CURRENT_LIST_DIR}/sdkconfig")', app_cmake)


class InternalOnlyChipsTest(unittest.TestCase):
    """ESP32-C3、ESP32-C6 没有外部内存：登记、配置、发布拦截三处要说同一件事。"""

    BOARDS = {"esp32c3": "boards/xmini/c3-v3/board.json",
              "esp32c6": "boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json"}

    def test_every_registered_component_has_matching_sdk_settings(self):
        """登记了库却没有对应配置，发布构建会既要求带库、又不让带库。"""
        components = json.loads((ROOT / "net/rtc/sources.json").read_text(encoding="utf-8"))["components"]
        self.assertEqual({entry["chip"] for entry in components}, set(build_3_0.PROFILES))
        for entry in components:
            with self.subTest(chip=entry["chip"]):
                profile = build_3_0.IDF / build_3_0.PROFILES[entry["chip"]]
                lines = (profile / "sdkconfig.tirtc").read_text(encoding="utf-8").splitlines()
                other = {"newlib": "PICOLIBC", "picolibc": "NEWLIB"}[entry["libc"]]
                self.assertIn(f"CONFIG_FREERTOS_HZ={entry['abi']['freertos_hz']}", lines)
                self.assertIn(f"CONFIG_LIBC_{entry['libc'].upper()}=y", lines)
                self.assertIn(f"# CONFIG_LIBC_{other} is not set", lines)
                cmake = profile / "CMakeLists.txt"
                if cmake.is_file():  # 自带工程的芯片要自己接开关，否则指定了目录也编不进去。
                    text = cmake.read_text(encoding="utf-8")
                    self.assertIn(f'set(XIAOTAI_TIRTC_PACKAGE "{entry["id"]}"', text)
                    for token in ("xiaotai_rtc_tirtc)", 'sdkconfig.tirtc")',
                                  'set(ENV{XIAOTAI_TIRTC_DIR} "${XIAOTAI_TIRTC_DIR}")'):
                        self.assertIn(token, text)

    def test_each_chip_resolves_only_its_own_package(self):
        from firmware import tirtc_policy

        for chip, manifest in self.BOARDS.items():
            board = json.loads((ROOT / manifest).read_text(encoding="utf-8"))
            profile = build_3_0.IDF / build_3_0.PROFILES[chip]
            with self.subTest(chip=chip), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                (root / "net/rtc").mkdir(parents=True)
                shutil.copyfile(ROOT / "net/rtc/sources.json", root / "net/rtc/sources.json")

                def resolve(**kwargs):
                    return tirtc_policy.resolve_tirtc_dir(root, board, profile_dir=profile, env={}, **kwargs)

                # 只取了别的芯片的包：不能自动拿来用。
                for other in ("esp32c3", "esp32c6", "esp32p4"):
                    if other != chip:
                        _make_fake_tirtc(root / f"tirtc-sdk/{other}-idf6.1")
                sdk, entry, source = resolve()
                self.assertEqual((sdk, entry["id"], source), (None, f"{chip}-idf6.1", "missing"))
                own = _make_fake_tirtc(root / f"tirtc-sdk/{chip}-idf6.1")
                self.assertEqual(resolve()[::2], (own.resolve(), "auto"))
                self.assertEqual(resolve(cli_tirtc_dir="")[::2], (None, "disabled"))
                (own / "include/tirtc/basedef.h").unlink()
                self.assertEqual(resolve()[::2], (None, "missing"))
                with self.assertRaisesRegex(ValueError, f"fetch {chip}-idf6.1"):
                    resolve(cli_tirtc_dir=str(own))

    def test_release_requires_the_package_and_development_says_what_is_off(self):
        for chip, manifest in self.BOARDS.items():
            name = json.loads((ROOT / manifest).read_text(encoding="utf-8"))["id"]
            env = {k: v for k, v in os.environ.items() if k not in ("XIAOTAI_TIRTC_DIR", "XIAOTAI_BUILD_PROFILE")}
            with self.subTest(board=name), tempfile.TemporaryDirectory() as tmp, \
                    mock.patch.dict(os.environ, env, clear=True):
                board = ROOT / manifest
                product = ROOT / "products/companion/product.json"
                with self.assertRaisesRegex(build_3_0.gen.ConfigError, f"fetch {chip}-idf6.1"):
                    build_3_0.stage(board, product, Path(tmp) / "release", None, release=True)
                self.assertFalse((Path(tmp) / "release").exists())
                notice = io.StringIO()
                with contextlib.redirect_stderr(notice):
                    build_3_0.stage(board, product, Path(tmp) / "plain", None)
                self.assertIn(f"fetch {chip}-idf6.1", notice.getvalue())
                sdk = _make_fake_tirtc(Path(tmp) / "sdk")
                notice = io.StringIO()
                with contextlib.redirect_stderr(notice):
                    _, project = build_3_0.stage(board, product, Path(tmp) / "with", sdk, release=True)
                self.assertNotIn("WARNING", notice.getvalue())
                self.assertEqual((project / "sdkconfig.tirtc").read_bytes(),
                                 (build_3_0.IDF / build_3_0.PROFILES[chip] / "sdkconfig.tirtc").read_bytes())


if __name__ == "__main__":
    unittest.main()
