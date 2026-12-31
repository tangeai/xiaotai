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
    def _run_configure(self, sanitize: bool, env: dict[str, str]) -> list[str]:
        recorded: list[list[str]] = []

        def fake_step(title, command, cwd=None, verbose=False):
            recorded.append(list(command))
            return types.SimpleNamespace(returncode=1, stdout="")

        args = types.SimpleNamespace(generator="Ninja", jobs=2, regex=None, verbose=False)
        with patch.dict(os.environ, env, clear=True), patch.object(runner, "step", side_effect=fake_step):
            runner.run_pass("sanitized" if sanitize else "stack", Path("/tmp/test-build"), sanitize, args)
        self.assertTrue(recorded)
        return recorded[0]

    def test_enables_lua_ui_when_lvgl9_is_present_on_sanitized_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp)
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            cmd = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": str(lvgl)})
            self.assertIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd)

    def test_does_not_enable_lua_ui_on_stack_pass(self):
        with tempfile.TemporaryDirectory() as tmp:
            lvgl = Path(tmp)
            (lvgl / "lvgl.h").write_text("/* stub */\n", encoding="utf-8")
            cmd = self._run_configure(False, {"XIAOTAI_HOST_LVGL9": str(lvgl)})
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd)

    def test_skips_lua_ui_gracefully_without_lvgl9(self):
        cmd_unset = self._run_configure(True, {})
        self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd_unset)
        with tempfile.TemporaryDirectory() as tmp:
            cmd_missing_hdr = self._run_configure(True, {"XIAOTAI_HOST_LVGL9": tmp})
            self.assertNotIn("-DXIAOTAI_HOST_LUA_UI=ON", cmd_missing_hdr)


if __name__ == "__main__":
    unittest.main()
