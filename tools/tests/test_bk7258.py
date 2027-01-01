#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression tests for BK7258 shared 3.0 component registration (xiaotai_components.cmake)."""
from __future__ import annotations

import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import generate_3_0_config as gen  # noqa: E402

BEKEN_COMPONENTS_CMAKE = ROOT / "firmware/beken/app/xiaotai_components.cmake"
COMPANION_PRODUCT = ROOT / "products/companion/product.json"
BK7258_BOARDS = (
    ROOT / "boards/mgkfb/bk7258/board.json",
    ROOT / "boards/lckfb/bk7258/board.json",
)

REGISTER_KEYWORDS = {
    "SRCS",
    "INCLUDE_DIRS",
    "PRIV_INCLUDE_DIRS",
    "REQUIRES",
    "PRIV_REQUIRES",
}


def _parse_register_sections(cmake_text: str) -> dict[str, list[str]]:
    match = re.search(r"armino_component_register\s*\((.*?)\)", cmake_text, re.S)
    if not match:
        return {}
    body = match.group(1)
    tokens = re.findall(r'"([^"]*)"|([^\s()]+)', body)
    sections: dict[str, list[str]] = {}
    current: str | None = None
    for quoted, bare in tokens:
        tok = quoted if bare == "" else bare
        if bare and bare in REGISTER_KEYWORDS:
            current = bare
            sections.setdefault(current, [])
        elif current is not None:
            sections[current].append(tok)
    return sections


def _prepare_beken_components(
    tmp_path: Path,
    gen_dir: Path,
    *,
    extra_cmake: str = "",
) -> Path:
    build_dir = tmp_path / "build"
    script = tmp_path / "prepare.cmake"
    include_gen = ""
    if (gen_dir / "xiaotai_3_0.cmake").is_file():
        include_gen = f'include("{gen_dir / "xiaotai_3_0.cmake"}")\n'
    script.write_text(
        f'set(CMAKE_BINARY_DIR "{build_dir}")\n'
        f"{include_gen}"
        f"{extra_cmake}\n"
        f'include("{BEKEN_COMPONENTS_CMAKE}")\n'
        f'xiaotai_beken_prepare_components("{ROOT}" "{gen_dir}")\n',
        encoding="utf-8",
    )
    result = subprocess.run(["cmake", "-P", str(script)], capture_output=True, text=True)
    if result.returncode:
        raise AssertionError(f"Component generation failed ({result.returncode}):\n{result.stderr}")
    return build_dir / "xiaotai_components"


class Bk7258ComponentsCmakeTests(unittest.TestCase):
    def test_http_perform_stack_budget(self) -> None:
        source = (ROOT / "port/beken/http.c").read_text(encoding="utf-8")
        perform = source.split("xiaotai_http_perform(", 1)[1].split("\n}", 1)[0]
        self.assertNotRegex(perform, r"\b(?:char|uint8_t)\s+\w+\s*\[")
        self.assertNotRegex(perform, r"\bhttp_origin_t\s+\w+\s*[;=]")

    def test_all_referenced_sources_and_include_dirs_exist(self) -> None:
        for board_manifest in BK7258_BOARDS:
            board_label = f"{board_manifest.parents[1].name}-{board_manifest.parent.name}"
            for tier_override in (None, "T1"):
                with self.subTest(board=board_label, tier=tier_override or "manifest"):
                    with tempfile.TemporaryDirectory() as tmp:
                        tmp_path = Path(tmp)
                        gen_dir = tmp_path / "gen"
                        gen_dir.mkdir()
                        files = gen.render(ROOT, board_manifest, COMPANION_PRODUCT)
                        for name, content in files.items():
                            (gen_dir / name).write_bytes(content)

                        extra = f'set(XIAOTAI_PRODUCT_TIER "{tier_override}")' if tier_override else ""
                        comp_root = _prepare_beken_components(tmp_path, gen_dir, extra_cmake=extra)
                        framework = comp_root / "xiaotai_framework" / "CMakeLists.txt"
                        self.assertRegex(
                            framework.read_text(encoding="utf-8"),
                            r"target_compile_definitions\(\$\{COMPONENT_LIB\}\s+PRIVATE\s+"
                            r"CONFIG_XIAOTAI_FRAMEWORK_OWNER_STACK_BYTES=16384\s*\)",
                        )
                        entries = sorted(comp_root.iterdir())
                        self.assertGreater(len(entries), 10)

                        checked_sources = 0
                        checked_includes = 0
                        for entry in entries:
                            if entry.is_symlink():
                                target = entry.resolve()
                                self.assertTrue(
                                    target.is_dir() and (target / "CMakeLists.txt").is_file(),
                                    f"symlink component {entry.name} points to missing target {target}",
                                )
                                continue

                            cmake_path = entry / "CMakeLists.txt"
                            self.assertTrue(cmake_path.is_file(), f"missing {cmake_path}")
                            text = cmake_path.read_text(encoding="utf-8")

                            for inc_match in re.finditer(r'include\("([^"]+)"\)', text):
                                inc_target = Path(inc_match.group(1))
                                self.assertTrue(
                                    inc_target.is_file(),
                                    f"{entry.name}: included CMake file does not exist: {inc_target}",
                                )

                            sections = _parse_register_sections(text)
                            for src in sections.get("SRCS", []):
                                src_path = Path(src)
                                self.assertTrue(
                                    src_path.is_file(),
                                    f"{entry.name}: missing SRCS file: {src_path}",
                                )
                                checked_sources += 1

                            for key in ("INCLUDE_DIRS", "PRIV_INCLUDE_DIRS"):
                                for inc in sections.get(key, []):
                                    inc_path = Path(inc)
                                    self.assertTrue(
                                        inc_path.is_dir(),
                                        f"{entry.name}: missing {key} directory: {inc_path}",
                                    )
                                    checked_includes += 1

                        self.assertGreater(checked_sources, 30)
                        self.assertGreater(checked_includes, 20)

                        panel_cmake = (comp_root / "xiaotai_status_panel/CMakeLists.txt").read_text(
                            encoding="utf-8"
                        )
                        panel_sections = _parse_register_sections(panel_cmake)
                        self.assertIn(str(ROOT / "app/ui_core/src/key_gesture.c"), panel_sections["SRCS"])
                        self.assertNotIn(
                            str(ROOT / "app/status_panel/src/key_gesture.c"),
                            panel_sections["SRCS"],
                        )
                        self.assertIn(str(ROOT / "app/ui_core/include"), panel_sections["INCLUDE_DIRS"])

    def test_xiaotai_cloud_requires_at_and_injects_board_and_profile_macros(self) -> None:
        cmake_src = BEKEN_COMPONENTS_CMAKE.read_text(encoding="utf-8")
        self.assertIn("XIAOTAI_BOARD_ID", cmake_src)
        self.assertIn("XIAOTAI_PROFILE_MODEL", cmake_src)

        # 1) Real mgkfb-bk7258 generated config: XIAOTAI_BOARD_ID set, XIAOTAI_PROFILE_MODEL unset.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            gen_dir = tmp_path / "gen"
            gen_dir.mkdir()
            files = gen.render(ROOT, ROOT / "boards/mgkfb/bk7258/board.json", COMPANION_PRODUCT)
            for name, content in files.items():
                (gen_dir / name).write_bytes(content)

            comp_root = _prepare_beken_components(tmp_path, gen_dir)
            cloud_cmake = (comp_root / "xiaotai_cloud/CMakeLists.txt").read_text(encoding="utf-8")
            sections = _parse_register_sections(cloud_cmake)
            assembly = ROOT / "core/cloud/assembly"
            expected = [assembly / f"{name}.c" for name in
                        ("live_start", "live_services", "online", "online_worker", "binding", "contact_sync", "factory_reset")]
            self.assertCountEqual([Path(src) for src in sections["SRCS"] if Path(src).parent == assembly],
                                  expected)
            self.assertNotIn("XIAOTAI_LIVE_NTP_", cloud_cmake)
            self.assertNotIn("XIAOTAI_LIVE_TIMEZONE=", cloud_cmake)
            all_requires = set(sections.get("REQUIRES", [])) | set(sections.get("PRIV_REQUIRES", []))
            self.assertIn("xiaotai_at", all_requires)
            self.assertIn(r'"XIAOTAI_BOARD_ID=\"mgkfb-bk7258\""', cloud_cmake)
            self.assertNotIn("XIAOTAI_PROFILE_MODEL=", cloud_cmake)

        # 2) Explicit profile_model override (e.g., board.json with profile_model) injects both macros.
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            gen_dir = tmp_path / "gen"
            gen_dir.mkdir()
            files = gen.render(ROOT, ROOT / "boards/mgkfb/bk7258/board.json", COMPANION_PRODUCT)
            for name, content in files.items():
                (gen_dir / name).write_bytes(content)

            comp_root = _prepare_beken_components(
                tmp_path,
                gen_dir,
                extra_cmake='set(XIAOTAI_PROFILE_MODEL "mgkfb-deployed-model")',
            )
            cloud_cmake = (comp_root / "xiaotai_cloud/CMakeLists.txt").read_text(encoding="utf-8")
            self.assertIn(r'"XIAOTAI_BOARD_ID=\"mgkfb-bk7258\""', cloud_cmake)
            self.assertIn(r'"XIAOTAI_PROFILE_MODEL=\"mgkfb-deployed-model\""', cloud_cmake)

    def test_cloud_clock_overrides(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for zone in ("UTC0", ""):
                values = {"XIAOTAI_LIVE_NTP_PRIMARY": "time.test",
                          "XIAOTAI_LIVE_NTP_SECONDARY": "backup.test",
                          "XIAOTAI_LIVE_TIMEZONE": zone}
                extra = "\n".join(f'set({key} "{value}")' for key, value in values.items())
                components = _prepare_beken_components(root, root, extra_cmake=extra)
                cloud = (components / "xiaotai_cloud/CMakeLists.txt").read_text(encoding="utf-8")
                for key, value in values.items():
                    self.assertIn(fr'"{key}=\"{value}\""', cloud)

    def test_cloud_rejects_empty_ntp_servers(self) -> None:
        for key in ("XIAOTAI_LIVE_NTP_PRIMARY", "XIAOTAI_LIVE_NTP_SECONDARY"):
            with self.subTest(key=key), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                with self.assertRaisesRegex(AssertionError, f"{key} must not be empty"):
                    _prepare_beken_components(root, root, extra_cmake=f'set({key} "")')

    def test_bk7258_aec_wiring_lwip_psram_and_camera_boot_reservation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            gen_dir = tmp_path / "gen"
            gen_dir.mkdir()
            files = gen.render(ROOT, ROOT / "boards/mgkfb/bk7258/board.json", COMPANION_PRODUCT)
            for name, content in files.items():
                (gen_dir / name).write_bytes(content)
            comp_root = _prepare_beken_components(tmp_path, gen_dir)
            hal_cmake = (comp_root / "xiaotai_hal/CMakeLists.txt").read_text(encoding="utf-8")
            hal_sections = _parse_register_sections(hal_cmake)
            self.assertIn(str(ROOT / "hal/beken/audio_aec_bk.c"), hal_sections["SRCS"])
            self.assertIn("XIAOTAI_AUDIO_AEC=1", hal_cmake)

        ap_cfg = (ROOT / "firmware/beken/app/ap/config/bk7258_ap/config").read_text(encoding="utf-8")
        self.assertIn("CONFIG_LWIP_MEM_LIBC_MALLOC=y", ap_cfg.splitlines())
        self.assertIn("CONFIG_LWIP_MEM_LIBC_MALLOC_USE_PSRAM=y", ap_cfg.splitlines())
        self.assertIn("CONFIG_CONTROLLER_AP_BUFFER_COPY=y", ap_cfg.splitlines())

        hooks_src = (ROOT / "firmware/beken/app/ap/beken_sdk_hooks.c").read_text(encoding="utf-8")
        self.assertIn("xiaotai_bk_camera_reserve(0U)", hooks_src)


if __name__ == "__main__":
    unittest.main()
