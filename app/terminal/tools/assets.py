#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Expand the pinned, generated C fonts and embed the product QR image."""
import gzip
import hashlib
import json
import sys
from pathlib import Path


def expand(out):
    root = Path(__file__).resolve().parents[1] / "assets"
    out.mkdir(parents=True, exist_ok=True)
    fonts = root / "fonts"
    for name, digest in json.loads((fonts / "generated.json").read_bytes()).items():
        if Path(name).name != name or not name.startswith("ui_font_") or not name.endswith(".c"):
            raise ValueError("unexpected font name")
        source = gzip.decompress((fonts / (name + ".gz")).read_bytes())
        if hashlib.sha256(source).hexdigest() != digest:
            raise ValueError(f"unexpected font content for {name}")
        (out / name).write_bytes(source)
    png = (root / "wx_xiaotai.png").read_bytes()
    lines = [",".join(str(x) for x in png[i:i+24]) for i in range(0, len(png), 24)]
    table = ",\n".join(lines)
    (out / "wechat_qr.h").write_bytes(
        ("static const uint8_t wechat_qr_start[] = {\n" + table + "\n};\n").encode("ascii"))


if __name__ == "__main__":
    expand(Path(sys.argv[1]))
