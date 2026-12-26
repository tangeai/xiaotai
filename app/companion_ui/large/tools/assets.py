#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build verified C fonts and embed the product QR image (host only)."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import caption_font

PROJECT = Path(__file__).resolve().parents[4]
QR_IMAGE = PROJECT / "product/assets/qr/wx_xiaotai.png"
LCD_SOURCE = PROJECT / "app/ui_themes/lcd_kit/assets/lcd_assets.json"


def verified_source(folder, manifest):
    if manifest["source_sha256"] != json.loads(LCD_SOURCE.read_bytes())["noto_sha256"]:
        raise ValueError("Noto Sans SC differs from the shared LCD source")
    override = os.environ.get("XIAOTAI_UI_FONT")
    target = Path(override).expanduser() if override else folder / "NotoSansSC-wght.ttf"
    if not target.exists() and not override:
        with tempfile.TemporaryDirectory(dir=folder) as temp:
            tmp = Path(temp) / target.name
            subprocess.run(["curl", "--fail", "--location", "--retry", "3", "--max-time", "300",
                            "--proto", "=https", "--proto-redir", "=https",
                            "-o", str(tmp), manifest["source_url"]], check=True)
            data = tmp.read_bytes()
            if hashlib.sha256(data).hexdigest() != manifest["source_sha256"]:
                raise ValueError("unexpected Noto Sans SC SHA-256")
            tmp.replace(target)
    data = target.read_bytes()
    if hashlib.sha256(data).hexdigest() != manifest["source_sha256"]:
        raise ValueError(f"unexpected Noto Sans SC SHA-256 for {target}")
    return data


def verify_render(folder, expected, manifest, counts, renderer):
    # Source verification is unconditional. Only the locked renderer has a
    # byte-for-byte reference raster. Other FreeType builds can hint differently.
    full = {item["size"]: item["glyphs"] for item in manifest["fonts"]}
    if counts != {**full, "caption": manifest["caption_supplement"]["glyphs"]}:
        raise ValueError("incomplete font coverage")
    if set(expected) != {p.name for p in folder.glob("*.c")}:
        raise ValueError("unexpected generated font names")
    actual = {name: hashlib.sha256((folder / name).read_bytes()).hexdigest() for name in expected}
    if actual != expected:
        changed = ", ".join(n for n in sorted(expected) if expected[n] != actual[n])
        if renderer == ("10.2.0", "2.13.2", "0.10.1"):
            raise ValueError(f"unexpected generated font SHA-256: {changed}")
        print(f"Font raster differs from the locked Pillow/FreeType/RAQM build: {renderer}, "
              f"{changed}. To reproduce the reference hashes, use the pinned wheels.", file=sys.stderr)
    return actual


def expand(out):
    root = Path(__file__).resolve().parents[1] / "assets"
    out.mkdir(parents=True, exist_ok=True)
    fonts = root / "fonts"
    expected = json.loads((fonts / "generated.json").read_bytes())
    manifest = json.loads((fonts / "manifest.json").read_bytes())
    data = verified_source(out, manifest)
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        folder = Path(tmp)
        try:
            from PIL import __version__, features
            renderer = (__version__, features.version("freetype2"), features.version("raqm"))
            counts = caption_font.build(data, folder)
        except ImportError as exc:
            raise SystemExit("Install app/companion_ui/large/tools/requirements.txt in the build environment") from exc
        actual = verify_render(folder, expected, manifest, counts, renderer)
        (out / "rendered.json").write_text(
            json.dumps({"renderer": renderer, "sha256": actual}, sort_keys=True, indent=2) + "\n",
            encoding="utf-8")
        for name in expected:
            (folder / name).replace(out / name)
    write_qr(out)


def check_qr_pixels(pixels):
    colors = {rgba for _, rgba in pixels.getcolors(2) or []}
    if colors != {(0, 0, 0, 255), (255, 255, 255, 255)} or pixels.width % 8:
        raise ValueError("expected a black-and-white, byte-aligned QR asset")


def write_qr(out):
    # The shared QR image is exactly two opaque colors. Pack its existing
    # pixels losslessly for LVGL I1, so the target needs no PNG decoder.
    from PIL import Image
    with Image.open(QR_IMAGE) as picture:
        pixels = picture.convert("RGBA")
        check_qr_pixels(pixels)
        bitmap = bytes([0, 0, 0, 255, 255, 255, 255, 255])
        bitmap += pixels.convert("1", dither=Image.Dither.NONE).tobytes()
        dims = f"#define WECHAT_QR_W {pixels.width}u\n#define WECHAT_QR_H {pixels.height}u\n"
    lines = [",".join(str(x) for x in bitmap[i:i+24]) for i in range(0, len(bitmap), 24)]
    table = ",\n".join(lines)
    (out / "wechat_qr.h").write_bytes(
        ("#ifndef APP_COMPANION_WECHAT_QR_H\n#define APP_COMPANION_WECHAT_QR_H\n"
         "#include <stdint.h>\n" + dims + "static const uint8_t wechat_qr_start[] = {\n"
         + table + "\n};\n#endif\n").encode("ascii"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path, help="local directory for the generated LVGL sources")
    expand(parser.parse_args().output)
