# SPDX-License-Identifier: MIT
"""Offline checks for the companion display assets. No font or Pillow required."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
PANEL = ROOT / "app/companion_ui/large"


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

    def test_derived_font_hashes_match_caption_and_base_sets(self):
        fonts = PANEL / "assets/fonts"
        meta = load(fonts / "manifest.json")
        expected = {Path(k).name: v for k, v in meta["sha256"].items() if k.endswith(".c")}
        self.assertEqual(set(expected), {f"ui_font_{size}.c" for size in (24, 28, 36, "clock_112")})
        expected["ui_font_caption_28.c"] = meta["caption_supplement"]["sha256"]
        self.assertEqual(load(fonts / "generated.json"), expected)
        self.assertEqual(meta["source_sha256"], meta["sha256"]["NotoSansSC-wght.ttf"])

    def test_renderer_verification_preserves_source_and_coverage_checks(self):
        folder = ROOT / "app/companion_ui/large/tools"
        self.assertNotIn("RV1106", (folder / "assets.py").read_text("utf-8"))
        spec = importlib.util.spec_from_file_location("panel_assets", folder / "assets.py")
        module = importlib.util.module_from_spec(spec)
        with patch.object(sys, "path", [str(folder), *sys.path]):
            spec.loader.exec_module(module)
        manifest = {"fonts": [{"size": 28, "glyphs": 3}], "caption_supplement": {"glyphs": 1}}
        counts = {28: 3, "caption": 1}
        expected = {"sample.c": hashlib.sha256(b"reference").hexdigest()}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            (path / "sample.c").write_bytes(b"other raster")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                module.verify_render(path, expected, manifest, counts, ("10.2.0", "2.13.2", "0.10.1"))
            with self.assertRaisesRegex(ValueError, "coverage"):
                module.verify_render(path, expected, manifest, {}, ("other", None, None))
            with patch("sys.stderr") as warning:
                actual = module.verify_render(path, expected, manifest, counts, ("other", None, None))
                warning.write.assert_called()
            self.assertEqual(actual["sample.c"], hashlib.sha256(b"other raster").hexdigest())

    def test_caption_font_and_original_glyphs(self):
        fonts = ROOT / "app/companion_ui/large/assets/fonts"
        manifest = json.loads((fonts / "manifest.json").read_bytes())
        generated = json.loads((fonts / "generated.json").read_bytes())
        self.assertEqual(generated["ui_font_caption_28.c"], manifest["caption_supplement"]["sha256"])
        self.assertEqual({name.rsplit("/", 1)[-1]: digest for name, digest in manifest["sha256"].items()
                          if name.endswith(".c")}, {name: digest for name, digest in generated.items()
                                                   if name != "ui_font_caption_28.c"})
        self.assertFalse(list(fonts.glob("*.gz")))
        # Offline host replay of the same charset and LVGL cmap writer.
        # The locked renderer checks all five rendered files as well as the TTF.
        spec = importlib.util.spec_from_file_location("caption_font", ROOT / "app/companion_ui/large/tools/caption_font.py")
        generator = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(generator)
        generator.check_single_cmap([1, 65535])
        generator.check_single_cmap(range(65534))
        for invalid in ([], [1, 65536], range(65535)):
            with self.assertRaisesRegex(ValueError, "map"):
                generator.check_single_cmap(invalid)
        with self.assertRaisesRegex(ValueError, "empty"):
            generator.generate(None, [])
        original, extra = generator.charsets()
        self.assertEqual(len(original), manifest["fonts"][0]["glyphs"])
        self.assertFalse(original & extra)
        self.assertNotIn(ord("诶"), extra)

        class Glyph:
            size = (1, 1)

            def __bytes__(self):
                return bytes([255])

            def getmask2(self, *args, **kwargs):
                return self, (0, 0)

            def getlength(self, char):
                return 1

        table, codes, _ = generator.generate(Glyph(), sorted(extra))
        self.assertEqual(set(codes), extra)
        supplement = table.decode("ascii")
        self.assertIn(".fallback=&ui_font_28", supplement)
        extra = set()
        for start, index in re.findall(r"\.range_start=(\d+), .*?\.unicode_list=codes_(\d+)", supplement):
            table = supplement.split(f"codes_{index}[] = {{", 1)[1].split("};", 1)[0]
            offsets = [int(n) for n in table.split(",") if n.strip()]
            self.assertEqual(offsets, sorted(set(offsets)))
            self.assertLess(max(offsets), 65535)
            extra.update(int(start) + n for n in offsets)
        self.assertEqual(len(extra), manifest["caption_supplement"]["glyphs"])
        self.assertFalse(original & extra)
        self.assertIn(ord("欸"), extra)
        self.assertIn(ord("诶"), original)
        self.assertFalse(set(map(ord, "欸咦嗯诶嘿哦噢啰囧喵，。！？……“”")) - (original | extra))

    def test_terminal_rejects_unknown_font_before_rendering(self):
        with tempfile.TemporaryDirectory() as tmp:
            font = Path(tmp) / "other.ttf"
            font.write_bytes(b"unverified")
            result = subprocess.run([sys.executable, "app/companion_ui/large/tools/assets.py", tmp],
                                    cwd=ROOT, capture_output=True, text=True,
                                    env=dict(os.environ, XIAOTAI_UI_FONT=str(font)))
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("unexpected Noto Sans SC SHA-256", result.stderr)
            self.assertFalse(list(Path(tmp).glob("*.c")))

    def test_lcd_source_and_verified_cache(self):
        folder = PANEL / "tools"
        spec = importlib.util.spec_from_file_location("companion_assets", folder / "assets.py")
        module = importlib.util.module_from_spec(spec)
        with patch.object(sys, "path", [str(folder), *sys.path]):
            spec.loader.exec_module(module)
        manifest = load(PANEL / "assets/fonts/manifest.json")
        self.assertEqual(manifest["source_sha256"], load(module.LCD_SOURCE)["noto_sha256"])
        self.assertIn(manifest["source_commit"], manifest["source_url"])
        self.assertEqual(module.QR_IMAGE, ROOT / "product/assets/qr/wx_xiaotai.png")
        self.assertTrue(module.QR_IMAGE.is_file())
        class Pixels:
            width = 8
            colors = [(1, (0, 0, 0, 255)), (7, (255, 255, 255, 255))]

            def getcolors(self, limit):
                return self.colors if len(self.colors) <= limit else None

        pixels = Pixels()
        module.check_qr_pixels(pixels)
        pixels.width = 7
        with self.assertRaisesRegex(ValueError, "byte-aligned"):
            module.check_qr_pixels(pixels)
        pixels.width = 8
        for colors in ([], Pixels.colors[:1], Pixels.colors + [(1, (99, 99, 99, 255))],
                       [Pixels.colors[0], (7, (255, 255, 255, 254))]):
            pixels.colors = colors
            with self.assertRaisesRegex(ValueError, "black-and-white"):
                module.check_qr_pixels(pixels)

        fixture = b"local test font"
        sha = hashlib.sha256(fixture).hexdigest()
        with tempfile.TemporaryDirectory() as temp, patch.dict(os.environ, XIAOTAI_UI_FONT=""), \
                patch.object(module, "LCD_SOURCE", Path(temp) / "lcd.json"), \
                patch.object(module.subprocess, "run") as curl:
            directory = Path(temp)
            cache = directory / "NotoSansSC-wght.ttf"
            module.LCD_SOURCE.write_text(json.dumps({"noto_sha256": sha}), encoding="utf-8")
            pin = dict(manifest, source_sha256=sha)
            with self.assertRaisesRegex(ValueError, "shared LCD"):
                module.verified_source(directory, manifest)
            curl.assert_not_called()

            def download(args, check):
                self.assertTrue(check)
                for opt in ("--proto", "--proto-redir"):
                    self.assertEqual(args[args.index(opt) + 1], "=https")
                Path(args[args.index("-o") + 1]).write_bytes(payload)

            curl.side_effect = download
            payload = b"wrong"
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                module.verified_source(directory, pin)
            self.assertFalse(cache.exists())
            payload = fixture
            self.assertEqual(module.verified_source(directory, pin), fixture)
            curl.reset_mock()
            self.assertEqual(module.verified_source(directory, pin), fixture)
            cache.write_bytes(b"changed")
            with self.assertRaisesRegex(ValueError, "SHA-256"):
                module.verified_source(directory, pin)
            curl.assert_not_called()


if __name__ == "__main__":
    unittest.main()
