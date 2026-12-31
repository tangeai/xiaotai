# SPDX-License-Identifier: MIT
"""Exercise both generated UI routes without the vendor SDK or network."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest

APP = Path(__file__).resolve().parents[1]
ROOT = APP.parents[2]

PROBE = """
cmake_minimum_required(VERSION 3.18)
project(ui_probe C)
include("${XIAOTAI_GENERATED_DIR}/xiaotai_3_0.cmake")
include("${APP}/xiaotai_components.cmake")
if(TRIM_PAGES)
    set(XIAOTAI_FEATURE_ROOM OFF)
    set(XIAOTAI_FEATURE_LIVE_VIEW 0)
endif()
xiaotai_beken_prepare_components("${APP}/../../.." "${XIAOTAI_GENERATED_DIR}")
function(armino_component_register)
    cmake_parse_arguments(arg "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES" ${ARGN})
    if(CMAKE_BUILD_EARLY_EXPANSION)
        file(WRITE "${CMAKE_BINARY_DIR}/${COMPONENT_LIB}.deps" "${arg_REQUIRES};${arg_PRIV_REQUIRES}")
        return()
    endif()
    add_library(${COMPONENT_LIB} STATIC ${arg_SRCS})
    target_include_directories(${COMPONENT_LIB} PUBLIC ${arg_INCLUDE_DIRS} PRIVATE ${arg_PRIV_INCLUDE_DIRS})
    target_link_libraries(${COMPONENT_LIB} PUBLIC ${arg_REQUIRES} PRIVATE ${arg_PRIV_REQUIRES})
endfunction()
function(probe COMPONENT_LIB dir)
    if(COMPONENT_LIB STREQUAL "ap")
        unset(XIAOTAI_UI_STACK)
    endif()
    set(CMAKE_BUILD_EARLY_EXPANSION ON)
    include("${dir}/CMakeLists.txt")
    set(CMAKE_BUILD_EARLY_EXPANSION OFF)
    add_subdirectory("${dir}" "${COMPONENT_LIB}")
endfunction()
foreach(name lvgl9 ui_core companion_ui status_panel cloud desk)
    set(dir "${XIAOTAI_BEKEN_COMPONENTS_ROOT}/xiaotai_${name}")
    if(EXISTS "${dir}/CMakeLists.txt")
        probe(xiaotai_${name} "${dir}")
    endif()
endforeach()
probe(ap "${APP}/ap")
"""


class UiAssembly(unittest.TestCase):
    def prepare_probe(self, root, board, stack):
        gen, build = root / "generated policy", root / "build"
        (root / "CMakeLists.txt").write_text(PROBE, encoding="utf-8")
        lvgl = root / "lvgl"
        if stack == "lvgl":
            (lvgl / "src").mkdir(parents=True)
            (lvgl / "lvgl.h").touch()
            (lvgl / "src/lv_init.c").touch()
        subprocess.run([
            sys.executable, "-B", ROOT / "tools/generate_3_0_config.py", "--board", board,
            "--product", ROOT / "products/companion/product.json", "--out", gen,
        ], check=True, stdout=subprocess.PIPE)
        config = (gen / "xiaotai_3_0.cmake").read_text(encoding="utf-8")
        self.assertIn(f'set(XIAOTAI_UI_STACK "{stack}")', config)
        configure = ["cmake", "-S", root, "-B", build, f"-DAPP={APP}",
                     f"-DXIAOTAI_GENERATED_DIR={gen}", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
        env = dict(os.environ, XT_LVGL_DIR=str(lvgl) if stack == "lvgl" else "")
        return configure, env, gen, build, lvgl

    def test_cloud_local_guide_reconfigure(self):
        with tempfile.TemporaryDirectory() as tmp:
            board = ROOT / "boards/lckfb/bk7258/board.json"
            configure, env, gen, build, _ = self.prepare_probe(Path(tmp).resolve(), board, "status")
            config = gen / "xiaotai_product_config.h"
            original = config.read_text(encoding="utf-8")
            omitted = "".join(line for line in original.splitlines(keepends=True)
                              if not line.startswith("#define XIAOTAI_AP_GUIDE_PROMPT "))
            header = build / "xiaotai_cloud/xiaotai_cloud_prompts/ap_guide_data.h"
            wav = ROOT / "product/assets/audio/prompts/ap_provisioning_guide_8k.wav"
            empty = omitted + '#define XIAOTAI_AP_GUIDE_PROMPT ""\n'
            for content, enabled in ((empty, False), (original, True), (omitted, False)):
                config.write_text(content, encoding="utf-8")
                subprocess.run(configure, env=env, check=True, stdout=subprocess.PIPE)
                entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
                flags = next(shlex.split(c["command"]) for c in entries
                             if c["file"].endswith("/core/cloud/assembly/live_start.c"))
                self.assertEqual("-DXIAOTAI_LOCAL_AP_GUIDE=1" in flags, enabled)
                self.assertEqual(f"-I{header.parent}" in flags, enabled)
                self.assertEqual(header.exists(), enabled)
                if enabled:
                    wrapper = build / "xiaotai_components/xiaotai_cloud/CMakeLists.txt"
                    body = wrapper.read_text(encoding="utf-8")
                    self.assertIn('/core/cloud/assembly/local_guide.cmake")', body)
                    self.assertIn(f'xiaotai_target_local_guide(${{COMPONENT_LIB}} "{gen}")', body)
                    data = header.read_text(encoding="utf-8").split("{", 1)[1].split("}", 1)[0]
                    self.assertEqual(bytes(int(b, 16) for b in data.split(",") if b), wav.read_bytes())

    def test_single_panel_lvgl_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            board = root / "boards/lckfb/bk7258/board.json"
            board.parent.mkdir(parents=True)
            data = json.loads((ROOT / "boards/lckfb/bk7258/board.json").read_text(encoding="utf-8"))
            data["peripherals"]["display"]["full_ui_capable"] = True
            board.write_text(json.dumps(data), encoding="utf-8")
            configure, env, *_ = self.prepare_probe(root, board, "lvgl")
            result = subprocess.run(configure, env=env, capture_output=True, text=True, encoding="utf-8")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("BK7258 lvgl currently supports only dual_eye", result.stderr)

    def test_board_routes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            for vendor, stack in (("mgkfb", "lvgl"), ("lckfb", "status")):
                with self.subTest(vendor=vendor):
                    board = ROOT / f"boards/{vendor}/bk7258/board.json"
                    configure, env, gen, build, lvgl = self.prepare_probe(root, board, stack)
                    policy = gen / "xiaotai_product_policy_gen.h"
                    if stack == "lvgl":
                        conflict = subprocess.run([*configure, "-DCONFIG_LVGL=ON"], env=env,
                                                  capture_output=True, text=True, encoding="utf-8")
                        self.assertNotEqual(conflict.returncode, 0)
                        self.assertIn("Disable the SDK LVGL", conflict.stderr)
                    for present in (True, False):
                        if not present:
                            policy.unlink()
                        subprocess.run([*configure, "-DCONFIG_LVGL=OFF", f"-DTRIM_PAGES={int(not present)}"],
                                       env=env, check=True, stdout=subprocess.PIPE)
                        entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
                        commands = {Path(c["file"]).name: shlex.split(c["command"]) for c in entries}
                        self.assertEqual(sum(c["file"].endswith("/key_gesture.c") for c in entries), 1)
                        self.assertIn("live_screen.c", commands)
                        for name in ("lv_init.c", "ui_lvgl.c", "companion_start.c", "dual_eye.c"):
                            self.assertEqual(name in commands, stack == "lvgl", name)
                        for target in ("ap", "xiaotai_cloud"):
                            deps = (build / f"{target}.deps").read_text(encoding="utf-8").split(";")
                            self.assertEqual("xiaotai_companion_ui" in deps, stack == "lvgl")
                        self.assertEqual("-DXIAOTAI_LIVE_COMPANION=1" in commands["live_start.c"], stack == "lvgl")
                        if stack == "status":
                            continue
                        self.assertNotRegex(str(entries), "lcd_kit|ui_font_cn_18|theme_lcd|compact_theme")
                        for name in ("lv_init.c", "dual_eye.c", "ui_lvgl.c"):
                            self.assertIn(f"-I{lvgl}", commands[name])
                            self.assertIn("-DLV_KCONFIG_IGNORE=1", commands[name])
                        for name in ("companion_start.c", "ui_lvgl.c"):
                            self.assertIn("-DCONFIG_XIAOTAI_UI_LVGL=1", commands[name])
                            self.assertIn("-DXIAOTAI_FEATURE_AI_TALK=1", commands[name])
                        for feature in ("room", "live_view"):
                            self.assertEqual(f"companion_pages_{feature}.c" in commands, present)
                            self.assertIn(f"-DXIAOTAI_FEATURE_{feature.upper()}={int(present)}",
                                          commands["companion_start.c"])
                        for theme in ("DUAL_EYE", "LCD320", "LCD480", "COMPACT"):
                            self.assertIn(f"-DXIAOTAI_UI_THEME_{theme}={int(theme == 'DUAL_EYE')}",
                                          commands["companion_start.c"])
                        brand = f'-DXIAOTAI_BRANDING_POLICY_HEADER="{policy}"'
                        self.assertEqual(brand in commands["companion_pages_home.c"], present)
                        self.assertNotIn(brand, commands["lv_init.c"])
                        self.assertNotIn(f"-I{lvgl}", commands["live_screen.c"])
                        self.assertIn("-DXIAOTAI_UI_HOST_PREVIEW=0", commands["ui_lvgl.c"])
                        for target, src in (("ui_core", "ui_lvgl.c"), ("status_panel", "key_gesture.c")):
                            header = build / f"xiaotai_{target}/policy/xiaotai_selected_policy.h"
                            self.assertEqual(header.exists(), present)
                            self.assertEqual(f"-I{header.parent}" in commands[src], present)
                            if present:
                                self.assertEqual(header.read_bytes(), policy.read_bytes())


if __name__ == "__main__":
    unittest.main()
