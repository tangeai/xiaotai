#!/usr/bin/env python3
"""Unit tests for tools/run_3_0_host_tests.py optional Lua UI auto-enable."""

from __future__ import annotations

import os
from pathlib import Path
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import run_3_0_host_tests as runner  # noqa: E402


class Run30HostTestsLuaUiTest(unittest.TestCase):
    def _run_configure(self, sanitize: bool, env: dict[str, str],
                       build_dir: Path = Path("/tmp/test-build")) -> list[str]:
        recorded: list[list[str]] = []

        def fake_step(title, command, cwd=None, verbose=False):
            recorded.append(list(command))
            return types.SimpleNamespace(returncode=1, stdout="")

        args = types.SimpleNamespace(generator="Ninja", jobs=2, regex=None, verbose=False)
        with patch.dict(os.environ, env, clear=True), patch.object(runner, "step", side_effect=fake_step):
            runner.run_pass("sanitized" if sanitize else "stack", build_dir, sanitize, args)
        self.assertTrue(recorded)
        return recorded[0]

    def _run_wsl(self, env: dict[str, str], argv: list[str] | None = None) -> dict[str, str]:
        captured: dict[str, object] = {}

        def fake_run(command, env=None, **kwargs):
            captured["command"] = list(command)
            captured["env"] = dict(env or {})
            return types.SimpleNamespace(returncode=0)

        with patch.dict(os.environ, env, clear=True), \
                patch.object(runner.shutil, "which", return_value="/usr/bin/wsl"), \
                patch.object(runner, "wsl_path", side_effect=lambda p: f"/mnt/c/{Path(p).name}"), \
                patch.object(runner.subprocess, "run", side_effect=fake_run):
            rc = runner.rerun_in_wsl(argv or [])
        self.assertEqual(rc, 0)
        return captured["env"]

    def test_enables_lua_ui_when_lvgl9_is_present_on_sanitized_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp)
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            cmd = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": str(lvgl)})
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd)
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=OFF", cmd)

    def test_does_not_enable_lua_ui_on_stack_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp)
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            cmd = self._run_configure(False, {"XIAOTAI_HOST_LVGL9": str(lvgl)})
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=OFF", cmd)
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd)

    def test_skips_lua_ui_gracefully_without_lvgl9(self):
        cmd_unset = self._run_configure(True, {})
        self.assertIn("-DXIAOTAI_HOST_LUA_UI=OFF", cmd_unset)
        self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd_unset)
        with tempfile.TemporaryDirectory() as tmp:
            cmd_missing_hdr = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": tmp})
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=OFF", cmd_missing_hdr)
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd_missing_hdr)

    def test_reused_build_dir_resets_lua_ui_to_off_without_lvgl9(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp) / "lvgl9"
            lvgl.mkdir()
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            build_dir = Path(tmp) / "build"
            first = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": str(lvgl)}, build_dir=build_dir)
            second = self._run_configure(True, {}, build_dir=build_dir)
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=ON", first)
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=OFF", second)
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", second)

    def test_has_lvgl9_matches_cmake_raw_env_without_strip(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp)
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            with patch.dict(os.environ, {"XIAOTAI_HOST_LVGL9": f" {lvgl} "}, clear=True):
                self.assertFalse(runner.has_lvgl9())
            cmd = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": f" {lvgl} "})
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=OFF", cmd)

    def test_rerun_in_wsl_wslenv_drive_posix_and_case_insensitive_dedup(self):
        env_drive = self._run_wsl({"XIAOTAI_HOST_LVGL9": r"C:\deps\lvgl9", "WSLENV": "FOO/u"})
        self.assertEqual(env_drive["WSLENV"], "FOO/u:XIAOTAI_HOST_LVGL9/p")

        env_posix = self._run_wsl({"XIAOTAI_HOST_LVGL9": "/opt/lvgl9"})
        self.assertEqual(env_posix["WSLENV"], "XIAOTAI_HOST_LVGL9")

        env_dedup_exact = self._run_wsl({
            "XIAOTAI_HOST_LVGL9": r"D:\deps\lvgl9",
            "WSLENV": "FOO/u:XIAOTAI_HOST_LVGL9/p",
        })
        self.assertEqual(env_dedup_exact["WSLENV"], "FOO/u:XIAOTAI_HOST_LVGL9/p")

        env_dedup_lower = self._run_wsl({
            "XIAOTAI_HOST_LVGL9": "/opt/lvgl9",
            "WSLENV": "FOO/u:xiaotai_host_lvgl9/u",
        })
        self.assertEqual(env_dedup_lower["WSLENV"], "FOO/u:xiaotai_host_lvgl9/u")

        env_unset = self._run_wsl({"WSLENV": "FOO/u"})
        self.assertEqual(env_unset["WSLENV"], "FOO/u")

    def test_host_test_targets_undef_ndebug_without_leaking_to_prod_libs(self):
        root = Path(__file__).resolve().parents[2]
        host_cmake = (root / "tests" / "host" / "xiaotai_host.cmake").read_text(encoding="utf-8")
        self.assertNotIn(
            "-UNDEBUG",
            host_cmake.split("function(xiaotai_host_test", 1)[0],
            "Do not leak -UNDEBUG into XIAOTAI_HOST_COMPILE_OPTIONS shared with production libraries",
        )
        helper_body = host_cmake.split("function(xiaotai_host_test", 1)[1]
        self.assertIn(
            'target_compile_options("${name}" PRIVATE ${XIAOTAI_HOST_COMPILE_OPTIONS} -UNDEBUG)',
            helper_body,
        )
        for rel in (
            "core/cloud/tests/CMakeLists.txt",
            "core/live/tests/CMakeLists.txt",
            "app/headless_key/tests/CMakeLists.txt",
        ):
            text = (root / rel).read_text(encoding="utf-8")
            self.assertIn("-UNDEBUG", text, f"Missing -UNDEBUG on raw test executable in {rel}")


if __name__ == "__main__":
    unittest.main()
