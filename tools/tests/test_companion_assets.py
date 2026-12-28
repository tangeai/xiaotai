# SPDX-License-Identifier: MIT
"""Offline checks for the companion display assets. No font or Pillow required."""
import hashlib
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[2]
COMPANION = ROOT / "app/companion_ui"
# The installer still distributes the original provenance and OFL copies.
PANEL = COMPANION / "large"
KIT = ROOT / "app/ui_themes/lcd_kit"
ASSETS = KIT / "assets"


def load(path):
    return json.loads(path.read_text(encoding="utf-8"))


def digest(path):
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()


class CompanionAssets(unittest.TestCase):
    def test_notice_copies_and_upstream_hashes(self):
        fonts = PANEL / "assets/fonts"
        seen = set()
        for name in ("manifest.json", "lvgl-built-in-fonts.json"):
            manifest = load(fonts / name)
            for source, upstream in manifest["sha256"].items():
                filename = Path(source).name
                if not filename.startswith("OFL-"):
                    continue
                self.assertRegex(upstream, r"^[0-9a-f]{64}\Z")
                data = (fonts / filename).read_bytes().replace(b"\r\n", b"\n")
                if filename in ("OFL-Montserrat-7.200.txt", "OFL-NotoSansSC.txt"):
                    # Only the trailing space on line 21 is absent in Git.
                    lines = data.splitlines(keepends=True)
                    self.assertEqual(lines[20], b"fonts, including any derivative works, can be bundled, embedded,\n")
                    lines[20] = lines[20][:-1] + b" \n"
                    data = b"".join(lines)
                self.assertEqual(hashlib.sha256(data).hexdigest(), upstream, filename)
                self.assertEqual(digest(fonts / filename), manifest["repository_sha256"][filename])
                seen.add(filename)
        self.assertEqual(seen, {p.name for p in fonts.glob("OFL-*.txt")})
        self.assertEqual(len(seen), 3)
        manifest = load(fonts / "lvgl-built-in-fonts.json")
        for item in manifest["fonts"]:
            self.assertIn(item["license_file"], seen)
            self.assertIn(manifest["lvgl_commit"], item["source_url"])
        self.assertTrue((ROOT / "product/assets/fonts/noto-sans-sc/OFL.txt").is_file())
        upstream = {item["purpose"]: item["sha256"] for item in manifest["upstream_license_sources"]}
        self.assertEqual(upstream, {
            "montserrat": manifest["sha256"]["OFL-Montserrat-7.200.txt"],
            "fa_original": manifest["sha256"]["OFL-FontAwesome-5.9.0.txt"],
        })

    def test_terminal_font_source_matches_packaged_notice(self):
        meta = load(PANEL / "assets/fonts/manifest.json")
        self.assertEqual(meta["source_sha256"], meta["sha256"]["NotoSansSC-wght.ttf"])
        self.assertEqual(meta["source_sha256"], load(ASSETS / "lcd_assets.json")["noto_sha256"])
        self.assertIn(meta["source_commit"], meta["source_url"])
        self.assertTrue((PANEL / "third_party/ui-notices.md").is_file())

    def test_shared_font_tables_and_icons_match_manifest(self):
        hashes = load(ASSETS / "lcd_assets.json")["generated_sha256"]
        self.assertEqual(set(hashes), {"lcd_icons.c", "lcd_icons.h", "lcd_font_num.c",
                                       "ui_font_cn_18.c", "ui_font_cn_18_supplement.c", "lcd_font_cn_26.c"})
        cmake = (KIT / "CMakeLists.txt").read_text("utf-8")
        for name, expected in hashes.items():
            self.assertEqual(digest(ASSETS / name), expected, name)
            if name.endswith(".c"):
                self.assertIn("assets/" + name, cmake)

    def test_shared_font_shards_match_includes_and_hashes(self):
        meta = load(ASSETS / "lcd_assets.json")
        included = set()
        for name in meta["generated_sha256"]:
            text = (ASSETS / name).read_text("utf-8")
            included.update(re.findall(r'#include\s+"(shards/[^"]+)"', text))
        self.assertTrue(included)
        self.assertEqual(included, set(meta["shards_sha256"]))
        for name, expected in meta["shards_sha256"].items():
            self.assertEqual(digest(ASSETS / name), expected, name)

    def test_terminal_uses_shared_assets_without_a_font_build(self):
        linux = (ROOT / "firmware/linux/app/CMakeLists.txt").read_text("utf-8")
        self.assertIn('add_subdirectory("${XT_ROOT}/app/ui_themes/lcd_kit" lcd_kit)', linux)
        self.assertIn("xt_lcd_kit", linux.split("target_link_libraries(xt_panel_replay PRIVATE")[1].split(")")[0])
        for path in (COMPANION / "CMakeLists.txt", COMPANION / "tests/CMakeLists.txt",
                     ROOT / "firmware/linux/app/CMakeLists.txt", ROOT / "tools/build_rv1106.py"):
            self.assertNotRegex(path.read_text("utf-8"), r"large/|XIAOTAI_(?:UI|RV1106)_FONT|caption_font|renderer\.cmake",
                                str(path))

    def test_retired_assets_are_absent(self):
        for name in ("tools/requirements.txt", "renderer.cmake", "assets/characters.txt",
                     "assets/fonts/generated.json"):
            self.assertFalse((PANEL / name).exists(), name)
        self.assertFalse((ROOT / "tests/host/terminal/panel_replay.c").exists())
        retired = {".c", ".h", ".inc", ".py", ".ttf", ".woff", ".gz", ".cmake"}
        self.assertEqual([p for p in PANEL.rglob("*") if p.suffix in retired], [])


if __name__ == "__main__":
    unittest.main()
