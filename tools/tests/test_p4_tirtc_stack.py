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

        # Product requiring RTC features (ai_talk / call / live_view / room).
        for feature in ("ai_talk", "call", "live_view", "room"):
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

        # BK7258 uses vendored TiRTC and esp32c3 has no component entry: neither triggers false guard.
        bk_board = json.loads((ROOT / "boards/lckfb/bk7258/board.json").read_text(encoding="utf-8"))
        c3_board = json.loads((ROOT / "boards/xmini/c3-v3/board.json").read_text(encoding="utf-8"))
        self.assertIsNone(tirtc_policy.find_tirtc_component(ROOT, "esp32c3", "6.1"))
        for other_board in (bk_board, c3_board):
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
            with mock.patch.dict(os.environ, {"IDF_PATH": str(fake_idf)}, clear=False), \
                 mock.patch.object(sys, "argv", argv), \
                 mock.patch.object(
                     build_3_0.tirtc_policy, "resolve_tirtc_dir",
                     return_value=(fake_sdk.resolve(), {"id": "esp32p4-idf6.1"}, "auto"),
                 ), \
                 mock.patch.object(build_3_0.subprocess, "call", return_value=0) as call:
                self.assertEqual(build_3_0.main(), 0)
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
        camera_csi = (ROOT / "hal/drivers/camera/esp-idf/camera_csi.c").read_text(encoding="utf-8")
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
                capture_output=True, text=True, check=False,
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
                capture_output=True, text=True, check=False,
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
                capture_output=True, text=True, env=env, check=False,
            )
            self.assertEqual(blocked.returncode, 2)
            self.assertIn("python3 tools/tirtc_sources.py fetch esp32p4-idf6.1", blocked.stderr)

    def test_app_cmakelists_removes_stale_non_tirtc_sdkconfig(self):
        app_cmake = (ROOT / "firmware/esp-idf/app/CMakeLists.txt").read_text(encoding="utf-8")
        self.assertIn('list(APPEND SDKCONFIG_DEFAULTS "sdkconfig.tirtc")', app_cmake)
        self.assertIn("removing stale sdkconfig to apply sdkconfig.tirtc", app_cmake)
        self.assertIn('file(REMOVE "${CMAKE_CURRENT_LIST_DIR}/sdkconfig")', app_cmake)


if __name__ == "__main__":
    unittest.main()
