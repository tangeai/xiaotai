#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Host tests for Beken build scripts and Armino component assembly."""
from __future__ import annotations

import json
import re
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from pathlib import Path

APP_DIR = Path(__file__).resolve().parents[1]
REPO_DIR = APP_DIR.parents[2]
sys.path.insert(0, str(APP_DIR / "tools"))
import render_kconfig  # noqa: E402


class BekenSharedBuildToolingTests(unittest.TestCase):
    def test_port_firmware_version(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "components").mkdir()
            (root / "driver").mkdir()
            (root / "sdkconfig.h").touch()
            (root / "components/log.h").touch()
            (root / "components/system.h").write_text("static inline void bk_reboot(void) {}\n")
            (root / "driver/trng.h").write_text("static inline int bk_rand(void) { return 0; }\n")
            (root / "probe.c").write_text(
                '#include <stdio.h>\n'
                '#include "xiaotai/port/sys.h"\n'
                '#ifdef XIAOTAI_FIRMWARE_VERSION\n#error version leaked to consumer\n#endif\n'
                'void xiaotai_log_quiet_for_restart(void) {}\n'
                'int main(void) {\n'
                '    xiaotai_firmware_t info;\n'
                '    xiaotai_firmware(&info);\n'
                '    puts(info.version);\n'
                '    return 0;\n'
                '}\n'
            )
            # Register only the system source from the native Armino component.
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.18)\n'
                'project(version_probe C)\n'
                'include(xiaotai_3_0.cmake)\n'
                f'include("{APP_DIR}/xiaotai_components.cmake")\n'
                f'xiaotai_beken_prepare_components("{REPO_DIR}" "${{CMAKE_SOURCE_DIR}}")\n'
                'macro(armino_component_register)\n'
                '    cmake_parse_arguments(PORT "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;PRIV_REQUIRES" ${ARGN})\n'
                '    list(FILTER PORT_SRCS INCLUDE REGEX "/sys[.]c$")\n'
                '    set(COMPONENT_LIB xiaotai_port)\n'
                '    add_library(xiaotai_port STATIC ${PORT_SRCS})\n'
                '    target_include_directories(xiaotai_port PUBLIC ${PORT_INCLUDE_DIRS} PRIVATE "${CMAKE_SOURCE_DIR}")\n'
                'endmacro()\n'
                'add_subdirectory("${XIAOTAI_BEKEN_COMPONENTS_ROOT}/xiaotai_port" port)\n'
                'add_executable(probe probe.c)\n'
                'target_link_libraries(probe PRIVATE xiaotai_port)\n'
            )
            for version in ("3.0.0-rc.3", "3.0.0-rc.3+build.5", None, ""):
                with self.subTest(version=version):
                    build = root / f"build-{version}"
                    config = "" if version is None else f'set(XIAOTAI_FIRMWARE_VERSION "{version}")\n'
                    (root / "xiaotai_3_0.cmake").write_text(config)
                    subprocess.run(["cmake", "-S", root, "-B", build], check=True, stdout=subprocess.PIPE)
                    subprocess.run(["cmake", "--build", build], check=True, stdout=subprocess.PIPE)
                    actual = subprocess.check_output([build / "probe"], text=True)
                    self.assertEqual(actual, (version or "3.0.0-dev") + "\n")

    def test_remote_control_has_one_definition_per_product_component(self) -> None:
        # Check before CMake deduplicates identical -D flags in compile_commands.json.
        for value, expected in ((None, []), ("0", ["0"]), ("OFF", ["0"]), ("ON", ["1"]), ("1", ["1"])):
            with self.subTest(remote=value), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                script = root / "prepare.cmake"
                script.write_text(
                    'set(XIAOTAI_PRODUCT_NEEDS NETWORK)\n'
                    f'include("{APP_DIR}/xiaotai_components.cmake")\n'
                    f'xiaotai_beken_prepare_components("{REPO_DIR}" "{root}")\n',
                    encoding="utf-8",
                )
                opts = [] if value is None else [f"-DXIAOTAI_FEATURE_REMOTE_CONTROL={value}"]
                subprocess.run(["cmake", *opts, "-P", str(script)], cwd=root, check=True)
                wrappers = root / "xiaotai_components"
                for name in ("api", "cloud", "desk", "status_panel"):
                    body = (wrappers / f"xiaotai_{name}/CMakeLists.txt").read_text(encoding="utf-8")
                    flags = re.findall(r"\bXIAOTAI_FEATURE_REMOTE_CONTROL=(\w+)", body)
                    self.assertEqual(flags, expected, name)

    def test_private_policy_is_removed_on_reconfigure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            gen = root / "generated policy"
            build = root / "build"
            subprocess.run([
                sys.executable, str(REPO_DIR / "tools/generate_3_0_config.py"),
                "--board", str(REPO_DIR / "boards/lckfb/bk7258/board.json"),
                "--product", str(REPO_DIR / "products/companion/product.json"), "--out", str(gen),
            ], check=True, stdout=subprocess.PIPE)
            # Reuse the SDK stand-in for early expansion and real target creation.
            (root / "CMakeLists.txt").write_text(
                'cmake_minimum_required(VERSION 3.18)\n'
                'project(policy_probe C)\n'
                f'include("{REPO_DIR}/firmware/esp-idf/app/tests/project.cmake")\n'
                f'include("{gen}/xiaotai_3_0.cmake")\n'
                f'include("{APP_DIR}/xiaotai_components.cmake")\n'
                f'xiaotai_beken_prepare_components("{REPO_DIR}" "{gen}")\n'
                'set(products xiaotai_status_panel xiaotai_desk xiaotai_cloud)\n'
                'set(XIAOTAI_COMPONENTS ${products} xiaotai_hal xiaotai_rtc)\n'
                'probe_components()\n'
                'add_library(consumer STATIC consumer.c)\n'
                'target_link_libraries(consumer PRIVATE ${products})\n',
                encoding="utf-8",
            )
            (root / "consumer.c").touch()
            policy = gen / "xiaotai_product_policy_gen.h"
            selected = {
                src: build / f"build-xiaotai_{component}/policy/xiaotai_selected_policy.h"
                for src, component in (("key_gesture.c", "status_panel"), ("call_ring.c", "desk"),
                                       ("binding.c", "cloud"))
            }
            # The SDK stand-in does not resolve REQUIRES to public include directories.
            includes = [f"-I{REPO_DIR}/{name}/include" for name in (
                "common/framework", "port", "port/host", "net/api", "core/media",
                "core/desk", "core/identity",
            )]
            # Reconfigure in place to catch accidental reuse of a stale private copy.
            for present in (True, False):
                if not present:
                    policy.unlink()
                subprocess.run(["cmake", "-S", str(root), "-B", str(build),
                                "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"], check=True, stdout=subprocess.PIPE)
                entries = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
                commands = {Path(c["file"]).name: c for c in entries}
                for src in ("hal.c", "rtc_session.c", "consumer.c"):
                    args = shlex.split(commands[src]["command"])
                    self.assertNotIn("XIAOTAI_BRANDING_POLICY_HEADER", commands[src]["command"], src)
                    for header in selected.values():
                        self.assertNotIn(f"-I{header.parent}", args, src)
                    if src != "hal.c":  # HAL already needs the generated board table.
                        self.assertNotIn(f"-I{gen}", args, src)
                for src, header in {"live_screen.c": policy, **selected}.items():
                    with self.subTest(source=src, present=present):
                        flags = shlex.split(commands[src]["command"])
                        panel = src in ("live_screen.c", "key_gesture.c")
                        branding = [a for a in flags if a.startswith("-DXIAOTAI_BRANDING_POLICY_HEADER")]
                        expected = [f'-DXIAOTAI_BRANDING_POLICY_HEADER="{policy}"'] if panel and present else []
                        self.assertEqual(branding, expected)
                        self.assertEqual(f"-I{gen}" in flags, panel and present)
                        # __has_include can silently fall back, so check actual compiler dependencies.
                        deps = root / f"{src}.d"
                        subprocess.run([
                            *flags, *includes, "-std=c11", "-MMD", "-MF", str(deps),
                        ], cwd=commands[src]["directory"], check=True)
                        dependencies = deps.read_text(encoding="utf-8").replace("\\ ", " ")
                        if present:
                            self.assertIn(str(header), dependencies)
                        else:
                            self.assertNotIn(header.name, dependencies)
                        if not panel:
                            self.assertNotIn(str(gen), dependencies)
                            config = header.with_name("xiaotai_product_config.h")
                            self.assertEqual(config.exists(), present)
                            if present:
                                self.assertNotIn("XIAOTAI_BOARD_", config.read_text(encoding="utf-8"))
                        if src in selected:
                            self.assertEqual(f"-I{header.parent}" in flags, present)
                            self.assertEqual(header.exists(), present)
                            if present:
                                self.assertEqual(header.read_bytes(), policy.read_bytes())

    def test_playout_invalidates_cached_build(self) -> None:
        def signature(mode: str) -> str:
            with patch.dict("os.environ", {"XIAOTAI_DEVICE_PLAYOUT": mode}):
                return render_kconfig.compute_build_signature(Path(__file__), Path(__file__), "default")

        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp)
            (out / render_kconfig.SIG_FILE).write_text(signature("0"))
            self.assertFalse(render_kconfig.is_stale_dir(out, signature("0")))
            self.assertTrue(render_kconfig.is_stale_dir(out, signature("1")))
            with self.assertRaises(ValueError):
                signature("ON")

    def test_render_kconfig_single_panel_touch_and_bssid(self) -> None:
        board = REPO_DIR / "boards/schema/fixtures/lckfb-bk7258-v3.json"
        with tempfile.TemporaryDirectory() as tmp:
            out_ap = Path(tmp) / "ap.config"
            out_cp = Path(tmp) / "cp.config"
            render_kconfig.render(
                board,
                APP_DIR / "ap/config/bk7258_ap/config",
                APP_DIR / "cp/config/bk7258/config",
                out_ap,
                out_cp,
            )
            ap_text = out_ap.read_text(encoding="utf-8")
            cp_text = out_cp.read_text(encoding="utf-8")
            self.assertIn("CONFIG_LCD_SPI_ST7789V2=y", ap_text)
            self.assertIn("# CONFIG_LCD_SPI_GC9D01 is not set", ap_text)
            self.assertIn("CONFIG_QSPI_LINE_MODE=1", ap_text)
            self.assertIn("CONFIG_PWM=y", ap_text)
            self.assertIn("CONFIG_DVP_CTRL_POWER_GPIO_ID=9", ap_text)
            self.assertIn("CONFIG_DVP_GC0308=y", ap_text)
            self.assertIn("CONFIG_DVP_GC2145=y", ap_text)
            self.assertIn("# CONFIG_TP is not set", ap_text)
            self.assertIn("CONFIG_BSSID_CONNECT=y", cp_text)
            self.assertIn("CONFIG_LDO3V3_CTRL_GPIO=13", cp_text)

    def test_render_kconfig_dual_panel_no_touch_and_bssid(self) -> None:
        board = REPO_DIR / "boards/schema/fixtures/mgkfb-bk7258-v3.json"
        with tempfile.TemporaryDirectory() as tmp:
            out_ap = Path(tmp) / "ap.config"
            out_cp = Path(tmp) / "cp.config"
            render_kconfig.render(
                board,
                APP_DIR / "ap/config/bk7258_ap/config",
                APP_DIR / "cp/config/bk7258/config",
                out_ap,
                out_cp,
            )
            ap_text = out_ap.read_text(encoding="utf-8")
            cp_text = out_cp.read_text(encoding="utf-8")
            self.assertIn("CONFIG_LCD_SPI_GC9D01=y", ap_text)
            self.assertIn("# CONFIG_LCD_SPI_ST7789V2 is not set", ap_text)
            self.assertIn("CONFIG_DVP_CTRL_POWER_GPIO_ID=49", ap_text)
            self.assertIn("# CONFIG_DVP_GC0308 is not set", ap_text)
            self.assertIn("CONFIG_DVP_GC2145=y", ap_text)
            self.assertIn("CONFIG_QSPI_LINE_MODE=1", ap_text)
            self.assertIn("CONFIG_BSSID_CONNECT=y", cp_text)
            self.assertIn("CONFIG_QSPI=y", cp_text)
            self.assertIn("CONFIG_LDO3V3_CTRL_GPIO=52", cp_text)

    def _select_compatible_product(self, board: Path) -> Path:
        board_data = json.loads(board.read_text(encoding="utf-8"))
        if str(REPO_DIR) not in sys.path:
            sys.path.insert(0, str(REPO_DIR))
        from tools.firmware import product_registry  # noqa: E402

        registry = product_registry.load_interaction_registry(REPO_DIR)
        for p in sorted((REPO_DIR / "products").glob("*/product.json")):
            data = json.loads(p.read_text(encoding="utf-8"))
            try:
                product_registry.resolve_product(data, board_data, registry)
                return p
            except ValueError:
                continue
        raise AssertionError(f"no compatible product found for {board}")

    def test_build_sh_argument_validation_and_invalid_variant(self) -> None:
        build_sh = APP_DIR / "tools/build.sh"
        bad = subprocess.run(["bash", str(build_sh), "--unknown"], capture_output=True, text=True, check=False)
        self.assertEqual(bad.returncode, 2)

        missing = subprocess.run(["bash", str(build_sh), "--dry-run"], capture_output=True, text=True, check=False)
        self.assertEqual(missing.returncode, 2)

        board = REPO_DIR / "boards/schema/fixtures/lckfb-bk7258-v3.json"
        product = self._select_compatible_product(board)
        with tempfile.TemporaryDirectory() as tmp:
            bad_var = subprocess.run(
                [
                    "bash",
                    str(build_sh),
                    "--board",
                    str(board),
                    "--product",
                    str(product),
                    "--variant",
                    "nonexistent-variant",
                    "--out",
                    str(Path(tmp) / "out"),
                    "--generated-dir",
                    str(Path(tmp) / "gen"),
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(bad_var.returncode, 0)
            self.assertIn("unsupported --variant 'nonexistent-variant'", bad_var.stderr)

    def test_board_switch_invalidates_generated_dir_and_stale_out(self) -> None:
        build_sh = APP_DIR / "tools/build.sh"
        board_a = REPO_DIR / "boards/schema/fixtures/lckfb-bk7258-v3.json"
        board_b = REPO_DIR / "boards/schema/fixtures/mgkfb-bk7258-v3.json"
        product_a = self._select_compatible_product(board_a)
        product_b = self._select_compatible_product(board_b)

        with tempfile.TemporaryDirectory() as tmp:
            gen_dir = Path(tmp) / "gen"
            out_dir = Path(tmp) / "out"

            # 1) First run for single-panel board A
            res_a = subprocess.run(
                [
                    "bash",
                    str(build_sh),
                    "--board",
                    str(board_a),
                    "--product",
                    str(product_a),
                    "--variant",
                    "default",
                    "--out",
                    str(out_dir),
                    "--generated-dir",
                    str(gen_dir),
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res_a.returncode, 0, msg=res_a.stderr)
            self.assertIn("DRY_RUN cp_bssid_connect=y", res_a.stdout)
            hdr_a = (gen_dir / "xiaotai_sdk_managed.h").read_text(encoding="utf-8")
            self.assertIn("XIAOTAI_SDK_DISPLAY_SPI_ID", hdr_a)
            self.assertNotIn("XIAOTAI_SDK_DISPLAY_LEFT_BUS", hdr_a)

            # An older generator can leave the same input signature but no boot URL.
            config = gen_dir / "xiaotai_product_config.h"
            original = config.read_text(encoding="utf-8")
            self.assertIn("XIAOTAI_PRODUCT_DISCOVERY_URL", original)
            config.write_text("".join(line for line in original.splitlines(keepends=True)
                                      if "XIAOTAI_PRODUCT_DISCOVERY_URL" not in line), encoding="utf-8")
            subprocess.run(res_a.args, check=True, stdout=subprocess.PIPE)
            self.assertEqual(config.read_text(encoding="utf-8"), original)

            # Seed simulated board-A build outputs in out_dir
            (out_dir / ".build" / "bk7258").mkdir(parents=True)
            (out_dir / ".build" / "bk7258" / "stale.obj").write_bytes(b"old")
            (out_dir / "all-app.bin").write_bytes(b"old-fw")
            sig_a = (gen_dir / ".xiaotai_build_sig").read_text(encoding="utf-8").strip()
            (out_dir / ".xiaotai_build_sig").write_text(sig_a + "\n", encoding="utf-8")

            # 2) Switch to dual-panel board B reusing the SAME gen_dir and out_dir
            res_b = subprocess.run(
                [
                    "bash",
                    str(build_sh),
                    "--board",
                    str(board_b),
                    "--product",
                    str(product_b),
                    "--variant",
                    "default",
                    "--out",
                    str(out_dir),
                    "--generated-dir",
                    str(gen_dir),
                    "--dry-run",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res_b.returncode, 0, msg=res_b.stderr)
            self.assertIn("stale_out=yes", res_b.stdout)
            hdr_b = (gen_dir / "xiaotai_sdk_managed.h").read_text(encoding="utf-8")
            self.assertIn("XIAOTAI_SDK_DISPLAY_LEFT_BUS", hdr_b)
            self.assertNotIn("XIAOTAI_SDK_DISPLAY_SPI_ID", hdr_b)

            # 3) clean_stale_out() MUST remove .build and stale firmware binaries on switch,
            #    and be a no-op once the signature matches.
            sig_b = (gen_dir / ".xiaotai_build_sig").read_text(encoding="utf-8").strip()
            self.assertNotEqual(sig_a, sig_b)
            self.assertTrue(render_kconfig.clean_stale_out(out_dir, sig_b))
            self.assertFalse((out_dir / ".build").exists())
            self.assertFalse((out_dir / "all-app.bin").exists())

            (out_dir / ".xiaotai_build_sig").write_text(sig_b + "\n", encoding="utf-8")
            (out_dir / "all-app.bin").write_bytes(b"new-fw")
            self.assertFalse(render_kconfig.clean_stale_out(out_dir, sig_b))
            self.assertTrue((out_dir / "all-app.bin").exists())

            # Temporary rendered configs must be cleaned up on exit.
            self.assertEqual(list((APP_DIR / "ap/config/bk7258_ap").glob("*.generated.config")), [])
            self.assertEqual(list((APP_DIR / "cp/config/bk7258").glob("*.generated.config")), [])

    def test_build_sh_rejects_same_out_and_generated_dir(self) -> None:
        build_sh = APP_DIR / "tools/build.sh"
        board = REPO_DIR / "boards/mgkfb/bk7258/board.json"
        product = REPO_DIR / "products/companion/product.json"
        with tempfile.TemporaryDirectory() as tmp:
            shared = Path(tmp) / "same"
            shared.mkdir()
            alias = Path(tmp) / "same_link"
            alias.symlink_to(shared)
            for out_arg, gen_arg in ((shared, shared), (shared, alias), (shared, shared / ".")):
                with self.subTest(out=str(out_arg), gen=str(gen_arg)):
                    res = subprocess.run(
                        [
                            "bash",
                            str(build_sh),
                            "--board",
                            str(board),
                            "--product",
                            str(product),
                            "--variant",
                            "default",
                            "--out",
                            str(out_arg),
                            "--generated-dir",
                            str(gen_arg),
                            "--dry-run",
                        ],
                        capture_output=True,
                        text=True,
                        check=False,
                    )
                    self.assertEqual(res.returncode, 2, msg=res.stdout + res.stderr)
                    self.assertIn("--out", res.stderr)
                    self.assertIn("--generated-dir", res.stderr)

    def test_xiaotai_components_forwards_bind_local_confirm_option(self) -> None:
        cmake_file = APP_DIR / "xiaotai_components.cmake"
        for opt_val, expect_define in (("OFF", False), ("ON", True)):
            with self.subTest(option=opt_val), tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                gen_dir = tmp_path / "gen"
                gen_dir.mkdir()
                (gen_dir / "xiaotai_sdk_managed.h").write_text(
                    "#define XIAOTAI_SDK_DISPLAY_LEFT_BUS 1\n"
                    "#define XIAOTAI_SDK_DISPLAY_RIGHT_BUS 0\n",
                    encoding="utf-8",
                )
                script = tmp_path / "run.cmake"
                script.write_text(
                    f'set(CMAKE_BINARY_DIR "{tmp_path / "build"}")\n'
                    'set(XIAOTAI_PRODUCT_TIER "T3")\n'
                    f'set(XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM {opt_val})\n'
                    f'include("{cmake_file}")\n'
                    f'xiaotai_beken_prepare_components("{REPO_DIR}" "{gen_dir}")\n',
                    encoding="utf-8",
                )
                subprocess.run(["cmake", "-P", str(script)], check=True, capture_output=True, text=True)
                cloud_cmake = (tmp_path / "build/xiaotai_components/xiaotai_cloud/CMakeLists.txt").read_text(
                    encoding="utf-8"
                )
                if expect_define:
                    self.assertIn("XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1", cloud_cmake)
                else:
                    self.assertNotIn("XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=1", cloud_cmake)
                self.assertIn("XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM", cmake_file.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
