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
    override = os.environ.get("XIAOTAI_RV1106_FONT")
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


def expand(out):
    root = Path(__file__).resolve().parents[1] / "assets"
    out.mkdir(parents=True, exist_ok=True)
    fonts = root / "fonts"
    expected = json.loads((fonts / "generated.json").read_bytes())
    data = verified_source(out, json.loads((fonts / "manifest.json").read_bytes()))
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        folder = Path(tmp)
        try:
            caption_font.build(data, folder)
        except ImportError as exc:
            raise SystemExit("Install app/status_panel/companion/tools/requirements.txt in the build environment") from exc
        if set(expected) != {p.name for p in folder.glob("*.c")}:
            raise ValueError("unexpected generated font names")
        for name, digest in expected.items():
            if hashlib.sha256((folder / name).read_bytes()).hexdigest() != digest:
                raise ValueError(f"unexpected {name} SHA-256, check Pillow and FreeType versions")
        for name in expected:
            (folder / name).replace(out / name)
    png = (root / "wx_xiaotai.png").read_bytes()
    lines = [",".join(str(x) for x in png[i:i+24]) for i in range(0, len(png), 24)]
    table = ",\n".join(lines)
    (out / "wechat_qr.h").write_bytes(
        ("static const uint8_t wechat_qr_start[] = {\n" + table + "\n};\n").encode("ascii"))


if __name__ == "__main__":
    expand(Path(sys.argv[1]))
