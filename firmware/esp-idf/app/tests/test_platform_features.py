#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run directly with Python 3 and CMake, without either vendor SDK."""

import json
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
FEATURES = "CALL WECHAT AI_TALK ROOM LIVE_VIEW VIDEO_CALL".split()
COMPONENTS = ("api identity media call ai_chat intercom protocol contacts desk bridge "
              "cloud desk_console status_panel rtc hal").split()


class PlatformFeatures(unittest.TestCase):
    def configure(self, sdk, bits, zero="0", board="", remote=None, network=True,
                  ui_stack="lvgl", lua_ui=None, lua_ui_cmake=None, spiram=False,
                  expect_error=None, sdkconfig_out=None):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp).resolve()
            gen = work / "generated"
            gen.mkdir()
            (gen / "xiaotai_board_gen.c").touch()
            config = ["set(XIAOTAI_GENERATED_BOARD ON)", f"set(XIAOTAI_UI_STACK {ui_stack})",
                      "set(XIAOTAI_COMPONENTS " + " ".join("xiaotai_" + c for c in COMPONENTS) + ")"]
            config.append(f'set(XIAOTAI_BOARD_ID "{board}")')
            if remote is not None:
                config.append(f"set(XIAOTAI_FEATURE_REMOTE_CONTROL {remote})")
                if network:
                    config.append("set(XIAOTAI_PRODUCT_NEEDS NETWORK)")
            for name, bit in zip(FEATURES, bits):
                config.append(f"set(XIAOTAI_FEATURE_{name} {zero if bit == '0' else bit})")
            (gen / "xiaotai_3_0.cmake").write_text("\n".join(config) + "\n")
            env = dict(os.environ, IDF_PATH=str(work), ARMINO_TOOLS_PATH=str(work),
                       ARMINO_SOC="bk7258_ap", XIAOTAI_TIRTC_DIR="", XIAOTAI_DEVICE_PLAYOUT="0")
            env.pop("XIAOTAI_ENABLE_LUA_UI", None)
            if lua_ui is not None:
                env["XIAOTAI_ENABLE_LUA_UI"] = str(lua_ui)
            if sdk == "esp-idf":
                source = work
                shutil.copy(HERE.parent / "CMakeLists.txt", source)
                project = work / "tools/cmake"
            else:
                source = ROOT / "firmware/beken/app"
                project = work / "build_tools/cmake"
            project.mkdir(parents=True)
            shutil.copy(HERE / "project.cmake", project)
            build = work / "build"
            cmake_cmd = [
                "cmake", "-S", source, "-B", build, "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON",
                f"-DXIAOTAI_ROOT={ROOT}", f"-DXIAOTAI_GENERATED_DIR={gen}",
                f"-DFETCHCONTENT_SOURCE_DIR_LVGL={work}", f"-DEXPECTED_BITS={bits or '111111'}",
            ]
            if lua_ui_cmake is not None:
                cmake_cmd.append(f"-DXIAOTAI_ENABLE_LUA_UI={lua_ui_cmake}")
            if spiram:
                cmake_cmd.append("-DCONFIG_SPIRAM=y")
            result = subprocess.run(
                cmake_cmd,
                env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
            if expect_error is not None:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn(expect_error, result.stdout)
                return set()
            if remote and not network:
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("remote_control requires NETWORK", result.stdout)
                return
            self.assertEqual(result.returncode, 0, result.stdout)
            if sdk == "esp-idf" and sdkconfig_out is not None:
                defaults_file = build / "sdkconfig_defaults.txt"
                self.assertTrue(defaults_file.is_file(), "sdkconfig_defaults.txt not generated")
                sdkconfig_out.extend(
                    line for line in defaults_file.read_text(encoding="utf-8").splitlines() if line
                )
            commands = json.loads((build / "compile_commands.json").read_text())
            expected = {f"-DXIAOTAI_FEATURE_{name}={bit}" for name, bit in zip(FEATURES, bits or "111111")}
            if remote is not None:
                expected.add(f"-DXIAOTAI_FEATURE_REMOTE_CONTROL={remote}")
            sources = set()
            for item in commands:
                path = Path(item["file"])
                if not path.is_relative_to(ROOT):
                    continue
                src = path.relative_to(ROOT).as_posix()
                if src.startswith(("core/ai_chat/src/", "core/intercom/src/", "core/contacts/src/")):
                    self.assertNotIn(src, sources, f"duplicate business source: {src}")
                sources.add(src)
                args = shlex.split(item["command"])
                stack_defs = {arg for arg in args if arg.startswith("-DCONFIG_XIAOTAI_UI_TASK_STACK_BYTES=")}
                lua_defs = {arg for arg in args if arg.startswith("-DXIAOTAI_ENABLE_LUA_UI=")}
                lua_enabled = (sdk == "esp-idf" and
                               str(lua_ui if lua_ui is not None else (lua_ui_cmake or "OFF")).upper()
                               in ("1", "ON", "TRUE"))
                if sdk == "esp-idf" and src.startswith("app/ui_core/"):
                    self.assertEqual(
                        stack_defs,
                        {"-DCONFIG_XIAOTAI_UI_TASK_STACK_BYTES=32768"} if lua_enabled else set(),
                        src,
                    )
                else:
                    self.assertFalse(stack_defs, src)
                if sdk == "esp-idf" and src.startswith("app/companion_ui/"):
                    self.assertEqual(lua_defs, {"-DXIAOTAI_ENABLE_LUA_UI=1"} if lua_enabled else set(), src)
                else:
                    self.assertFalse(lua_defs, src)
                budget = {arg for arg in args if arg.startswith("-DXIAOTAI_MJPEG_VIEW_FPS=")}
                fast = (sdk == "esp-idf" and board == "lckfb-szpi-esp32s3" and
                        (bits or "111111")[4] == "1" and src.startswith("core/media/"))
                self.assertEqual(budget, {"-DXIAOTAI_MJPEG_VIEW_FPS=12"} if fast else set(), src)
                flags = {arg for arg in args if arg.startswith("-DXIAOTAI_FEATURE_")}
                if src.startswith(("core/", "app/", "net/api/", "assembly/")) and not src.startswith("app/lua_ui/"):
                    self.assertEqual(flags, expected, src)
                else:
                    self.assertFalse(flags, src)
                if src.startswith("core/"):
                    self.assertNotIn(str(gen), item["command"], src)
                    self.assertNotIn("-include", args, src)
                if sdk == "esp-idf" and src in ("core/cloud/assembly/live_start.c", "core/cloud/assembly/live_services.c"):
                    self.assertIn("xiaotai_live_start.dir", item["command"])
            self.assertIn("assembly/live_start.c", sources)
            self.assertIn("net/rtc/src/rtc_session.c", sources)
            self.assertIn("hal/src/hal.c", sources)
            self.assertTrue({"net/api/src/cloud_ai_wire.c", "net/api/src/cloud_rtc.c",
                             "net/api/src/cloud_rtc_control.c", "net/api/src/cloud_rtc_notifications.c",
                             "core/cloud/assembly/live_start.c", "core/cloud/assembly/live_services.c",
                             "core/ai_chat/src/ai_worker.c",
                             "core/ai_chat/src/ai_session.c", "core/ai_chat/src/ai_actions.c",
                             "core/ai_chat/src/ai_handoff.c",
                             "core/intercom/src/live_session_room.c", "core/intercom/src/room_join.c",
                             "core/intercom/src/room_io.c", "core/live/src/room_owner.c",
                             "core/contacts/src/contact_identity.c", "core/live/src/contact_owner.c",
                             "core/call/src/call.c", "core/intercom/src/intercom.c",
                             "app/status_panel/src/live_screen.c"} <= sources)
            call, wechat, ai, room, view, video = bits or "111111"
            if sdk == "esp-idf":
                self.assertIn("net/rtc/src/rtc_loopback.c", sources)
                companion = call == ai == "1"
                self.assertEqual("app/companion_ui/src/companion_ui.c" in sources, companion)
                for page, enabled in (("room", room), ("live_view", view)):
                    self.assertEqual(f"app/companion_ui/src/companion_pages_{page}.c" in sources,
                                     companion and enabled == "1")
            else:
                self.assertEqual("net/rtc/src/rtc_loopback.c" in sources, "1" in (call, wechat, video))
            return sources

    def test_remote_control_is_independent_of_video(self):
        for sdk in ("esp-idf", "beken"):
            with self.subTest(sdk=sdk, network=False):
                self.configure(sdk, "000000", remote=1, network=False)
            for bits in ("000000", "000010"):
                for remote in (0, 1):
                    with self.subTest(sdk=sdk, bits=bits, remote=remote):
                        self.configure(sdk, bits, remote=remote)

    def test_view_budget(self):
        for board in ("lckfb-szpi-esp32s3", "m5stack-cores3-lite", "waveshare-esp32p4-touch-lcd-43c-v10"):
            for bits in ("111111", "111101"):
                with self.subTest(board=board, bits=bits):
                    self.assertIn("core/media/src/video.c", self.configure("esp-idf", bits, board=board))

    def test_lua_ui_opt_in_and_psram_gate(self):
        def has_lua_sdkconfig(defaults):
            return any(entry.replace("\\", "/").endswith("firmware/esp-idf/app/sdkconfig.lua")
                       for entry in defaults)

        default_sdkconfig = []
        default_sources = self.configure("esp-idf", "111111", spiram=True,
                                         sdkconfig_out=default_sdkconfig)
        self.assertNotIn("app/lua_ui/src/lua_ui.c", default_sources)
        self.assertNotIn("app/companion_ui/src/companion_lua_host.c", default_sources)
        self.assertFalse(has_lua_sdkconfig(default_sdkconfig), default_sdkconfig)

        env_off_sdkconfig = []
        env_off_sources = self.configure("esp-idf", "111111", lua_ui="OFF", spiram=True,
                                         sdkconfig_out=env_off_sdkconfig)
        self.assertNotIn("app/lua_ui/src/lua_ui.c", env_off_sources)
        self.assertNotIn("app/companion_ui/src/companion_lua_host.c", env_off_sources)
        self.assertFalse(has_lua_sdkconfig(env_off_sdkconfig), env_off_sdkconfig)

        enabled_sdkconfig = []
        enabled_sources = self.configure("esp-idf", "111111", lua_ui="ON", spiram=True,
                                         sdkconfig_out=enabled_sdkconfig)
        self.assertIn("app/lua_ui/src/lua_ui.c", enabled_sources)
        self.assertIn("app/companion_ui/src/companion_lua_host.c", enabled_sources)
        self.assertTrue(has_lua_sdkconfig(enabled_sdkconfig), enabled_sdkconfig)

        cmake_sdkconfig = []
        cmake_enabled_sources = self.configure("esp-idf", "111111", lua_ui_cmake="ON", spiram=True,
                                               sdkconfig_out=cmake_sdkconfig)
        self.assertIn("app/lua_ui/src/lua_ui.c", cmake_enabled_sources)
        self.assertIn("app/companion_ui/src/companion_lua_host.c", cmake_enabled_sources)
        self.assertTrue(has_lua_sdkconfig(cmake_sdkconfig), cmake_sdkconfig)

        self.configure("esp-idf", "111111", lua_ui="ON", spiram=False,
                       expect_error="external RAM")
        self.configure("esp-idf", "111111", ui_stack="status", lua_ui="ON", spiram=True,
                       expect_error="LVGL target")
        self.configure("esp-idf", "111111", lua_ui="invalid", spiram=True,
                       expect_error="XIAOTAI_ENABLE_LUA_UI must be ON/OFF, TRUE/FALSE, or 1/0")
        self.configure("esp-idf", "111111", lua_ui_cmake="invalid", spiram=True,
                       expect_error="XIAOTAI_ENABLE_LUA_UI must be ON/OFF, TRUE/FALSE, or 1/0")

    def test_lua_sdkconfig_staleness_and_toggle(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp).resolve()
            gen = work / "generated"
            gen.mkdir()
            (gen / "xiaotai_board_gen.c").touch()
            config = [
                "set(XIAOTAI_GENERATED_BOARD ON)",
                "set(XIAOTAI_UI_STACK lvgl)",
                "set(XIAOTAI_COMPONENTS " + " ".join("xiaotai_" + c for c in COMPONENTS) + ")",
                'set(XIAOTAI_BOARD_ID "m5stack-cores3-lite")',
            ]
            for name in FEATURES:
                config.append(f"set(XIAOTAI_FEATURE_{name} 1)")
            (gen / "xiaotai_3_0.cmake").write_text("\n".join(config) + "\n")
            shutil.copy(HERE.parent / "CMakeLists.txt", work)
            project = work / "tools/cmake"
            project.mkdir(parents=True)
            shutil.copy(HERE / "project.cmake", project)
            build = work / "build"
            sdkconfig = work / "sdkconfig"

            def run_cfg(lua_ui_val):
                env = dict(os.environ, IDF_PATH=str(work), XIAOTAI_TIRTC_DIR="",
                           XIAOTAI_DEVICE_PLAYOUT="0", XIAOTAI_ENABLE_LUA_UI=lua_ui_val)
                cmd = [
                    "cmake", "-S", work, "-B", build,
                    f"-DXIAOTAI_ROOT={ROOT}", f"-DXIAOTAI_GENERATED_DIR={gen}",
                    f"-DFETCHCONTENT_SOURCE_DIR_LVGL={work}", "-DEXPECTED_BITS=111111",
                    "-DCONFIG_SPIRAM=y",
                ]
                res = subprocess.run(cmd, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
                self.assertEqual(res.returncode, 0, res.stdout)
                return res.stdout

            # 1. Realistic ESP-IDF sdkconfig using `# CONFIG_... is not set` must NOT be deleted on ON.
            valid_lua_sdkconfig = "\n".join([
                "CONFIG_LV_USE_FLOAT=y",
                "CONFIG_LV_DRAW_SW_COMPLEX=y",
                "CONFIG_LV_GRADIENT_MAX_STOPS=4",
                "CONFIG_LV_FONT_MONTSERRAT_20=y",
                "CONFIG_LV_FONT_MONTSERRAT_28=y",
                "# CONFIG_LV_USE_ASSERT_MALLOC is not set",
                "",
            ])
            sdkconfig.write_text(valid_lua_sdkconfig, encoding="utf-8")
            run_cfg("ON")
            self.assertTrue(sdkconfig.is_file(), "valid ESP-IDF sdkconfig must not be deleted")

            # 2. Stale sdkconfig with CONFIG_LV_USE_ASSERT_MALLOC=y MUST be deleted on ON.
            stale_sdkconfig = valid_lua_sdkconfig.replace(
                "# CONFIG_LV_USE_ASSERT_MALLOC is not set", "CONFIG_LV_USE_ASSERT_MALLOC=y"
            )
            sdkconfig.write_text(stale_sdkconfig, encoding="utf-8")
            run_cfg("ON")
            self.assertFalse(sdkconfig.exists(), "stale sdkconfig with ASSERT_MALLOC=y must be removed")

            # 3. Switching ON -> OFF must delete old Lua sdkconfig so Lua flags do not leak.
            sdkconfig.write_text(valid_lua_sdkconfig, encoding="utf-8")
            run_cfg("OFF")
            self.assertFalse(sdkconfig.exists(), "ON -> OFF toggle must remove stale Lua sdkconfig")

            # 4. Staying OFF -> OFF preserves sdkconfig; toggling OFF -> ON removes it.
            sdkconfig.write_text("# non-lua sdkconfig\n", encoding="utf-8")
            run_cfg("OFF")
            self.assertTrue(sdkconfig.is_file(), "OFF -> OFF reconfigure must preserve sdkconfig")
            run_cfg("ON")
            self.assertFalse(sdkconfig.exists(), "OFF -> ON toggle must remove stale non-Lua sdkconfig")

    def test_platforms(self):
        for sdk in ("esp-idf", "beken"):
            for bits in ("111111", "001000", "111100", "100010", "101010",
                         "010000", "000100", "000001", "000000"):
                with self.subTest(sdk=sdk, bits=bits):
                    sources = self.configure(sdk, bits)
                    if bits == "111111":
                        self.assertEqual(sources, self.configure(sdk, ""))
                    if bits == "100010":
                        self.assertEqual(sources, self.configure(sdk, bits, zero="OFF"))


if __name__ == "__main__":
    unittest.main()
