#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Build verified C fonts and embed the product QR image (host only)."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import caption_font


def verified_source(folder, manifest):
    override = os.environ.get("XIAOTAI_UI_FONT")
    target = Path(override).expanduser() if override else folder / "NotoSansSC-wght.ttf"
    if not target.exists() and not override:
        with tempfile.NamedTemporaryFile(dir=folder) as tmp:
            subprocess.run(["curl", "--fail", "--location", "--retry", "3", "--max-time", "300",
                            "--proto", "=https", "-o", tmp.name, manifest["source_url"]], check=True)
            data = Path(tmp.name).read_bytes()
            if hashlib.sha256(data).hexdigest() != manifest["source_sha256"]:
                raise ValueError("unexpected Noto Sans SC SHA-256")
            target.write_bytes(data)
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
            raise SystemExit("Install app/status_panel/companion/tools/requirements.txt in the build environment") from exc
        actual = verify_render(folder, expected, manifest, counts, renderer)
        (out / "rendered.json").write_text(
            json.dumps({"renderer": renderer, "sha256": actual}, sort_keys=True, indent=2) + "\n",
            encoding="utf-8")
        for name in expected:
            (folder / name).replace(out / name)
    png = (root / "wx_xiaotai.png").read_bytes()
    lines = [",".join(str(x) for x in png[i:i+24]) for i in range(0, len(png), 24)]
    table = ",\n".join(lines)
    (out / "wechat_qr.h").write_bytes(
        ("static const uint8_t wechat_qr_start[] = {\n" + table + "\n};\n").encode("ascii"))


if __name__ == "__main__":
    expand(Path(sys.argv[1]))
