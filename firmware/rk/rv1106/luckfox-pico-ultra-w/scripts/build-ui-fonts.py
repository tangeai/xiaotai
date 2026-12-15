#!/usr/bin/env python3
"""Rebuild bounded LVGL 8 fonts from the pinned OFL Noto Sans SC source.

Requires Pillow on the build host, never on the device.
24/28/36 px: GB2312 Chinese, printable ASCII, punctuation and UI characters.
112 px: clock digits, colon and dash only, at weight 600.
No platform-installed fonts are read. Run after changing UI strings.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import urllib.request

ROOT = Path(__file__).resolve().parent.parent
FONT_DIR = ROOT / "assets/ui/fonts"
SOURCE = FONT_DIR / "NotoSansSC-wght.ttf"
PIN = "2894aab31764f10f29c421bdfd2340d3b382d384"
FONT_URL = f"https://raw.githubusercontent.com/google/fonts/{PIN}/ofl/notosanssc/NotoSansSC%5Bwght%5D.ttf"
LICENSE_URL = f"https://raw.githubusercontent.com/google/fonts/{PIN}/ofl/notosanssc/OFL.txt"


def obtain(url, dest):
    temporary = dest.with_suffix(dest.suffix + ".tmp")
    with urllib.request.urlopen(url, timeout=60) as response, temporary.open("wb") as out:
        while chunk := response.read(1024 * 1024):
            out.write(chunk)
    temporary.replace(dest)


def supported_codepoints(path):
    """Read a Unicode cmap (format 4/12) without a system-font dependency."""
    data = path.read_bytes()
    count = struct.unpack_from(">H", data, 4)[0]
    tables = {}
    for n in range(count):
        tag, _, offset, length = struct.unpack_from(">4sIII", data, 12+n*16)
        tables[tag] = (offset, length)
    base, _ = tables[b"cmap"]
    count = struct.unpack_from(">H", data, base+2)[0]
    result = set()
    for n in range(count):
        platform, encoding, offset = struct.unpack_from(">HHI", data, base+4+n*8)
        if platform not in (0, 3):
            continue
        p = base+offset
        fmt = struct.unpack_from(">H", data, p)[0]
        if fmt == 12:
            groups = struct.unpack_from(">I", data, p+12)[0]
            for g in range(groups):
                first, last, glyph = struct.unpack_from(">III", data, p+16+g*12)
                result.update(range(first + (glyph == 0), last+1))
        elif fmt == 4:
            segments = struct.unpack_from(">H", data, p+6)[0]//2
            end_at, start_at = p+14, p+16+segments*2
            for g in range(segments):
                first = struct.unpack_from(">H", data, start_at+g*2)[0]
                last = struct.unpack_from(">H", data, end_at+g*2)[0]
                if first != 0xffff:
                    result.update(range(first, last+1))
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--download", action="store_true", help="download pinned OFL inputs")
    parser.add_argument("--check", action="store_true", help="verify generated manifest/source hashes")
    parser.add_argument("--clock-only", action="store_true", help="rebuild the small 112px clock subset only")
    args = parser.parse_args()
    FONT_DIR.mkdir(parents=True, exist_ok=True)
    if args.download:
        obtain(FONT_URL, SOURCE)
        obtain(LICENSE_URL, FONT_DIR / "OFL-NotoSansSC.txt")
    manifest_path = FONT_DIR / "manifest.json"
    if args.check:
        for check_path in (manifest_path, FONT_DIR / "lvgl-built-in-fonts.json"):
            manifest = json.loads(check_path.read_text("utf-8"))
            for relative, digest in manifest["sha256"].items():
                if hashlib.sha256((ROOT / relative).read_bytes()).hexdigest() != digest:
                    raise SystemExit(f"Font input/output mismatch: {relative}")
        print("Pinned UI font hashes verified")
        return
    from PIL import Image, ImageDraw, ImageFont
    if not SOURCE.exists():
        raise SystemExit("Run with --download once to fetch the pinned OFL source")
    digest = hashlib.sha256(SOURCE.read_bytes()).hexdigest()
    if manifest_path.exists():
        old = json.loads(manifest_path.read_text("utf-8"))
        if old.get("source_sha256") != digest:
            raise SystemExit("Source font hash differs from the pinned generated manifest")
    cmap = supported_codepoints(SOURCE)
    ui_source = "\n".join(p.read_text("utf-8") for p in sorted((ROOT / "src/ui").glob("*.c")))
    ui_chars = {ord(c) for c in ui_source if ord(c) >= 0x80}
    shared = set(range(0x20, 0x7f)) | ui_chars | {ord(c) for c in "，。！？；：、（）【】《》‘’“”…—·℃％～"}
    full = set(shared)
    for a in range(0xb0, 0xf8):
        for b in range(0xa1, 0xff):
            try:
                full.add(ord(bytes((a, b)).decode("gb2312")))
            except UnicodeDecodeError:
                pass
    result = {
        "source_url": FONT_URL, "source_commit": PIN, "source_sha256": digest,
        "license": "SIL Open Font License 1.1", "license_url": LICENSE_URL,
        "policy": "24/28/36px GB2312+ASCII+UI for dynamic Chinese captions; 112px clock digits/colon/dash. Non-covered glyphs use LVGL fallback.",
        "fonts": [], "sha256": {},
    }
    if args.clock_only:
        if not manifest_path.exists():
            raise SystemExit("Build the regular UI fonts first")
        previous = json.loads(manifest_path.read_text("utf-8"))
        result["fonts"] = [entry for entry in previous["fonts"] if entry["size"] != 112]
        result["sha256"] = {p: h for p, h in previous["sha256"].items() if not p.endswith("ui_font_clock_112.c")}
    for size in ((112,) if args.clock_only else (24, 28, 36, 112)):
        charset = {ord(c) for c in " -0123456789:"} if size == 112 else full
        points = sorted(cp for cp in charset if cp in cmap)
        missing = sorted(cp for cp in ui_chars if cp not in cmap)
        if missing:
            raise SystemExit("Noto source missing UI glyphs: " + repr(missing))
        font = ImageFont.truetype(str(SOURCE), size)
        if hasattr(font, "set_variation_by_axes"):
            font.set_variation_by_axes([600 if size == 112 else 400])
        bitmap = bytearray()
        glyphs = ["    {.bitmap_index=0, .adv_w=0, .box_w=0, .box_h=0, .ofs_x=0, .ofs_y=0}"]
        for cp in points:
            char = chr(cp)
            x0, y0, x1, y1 = font.getbbox(char, anchor="ls")
            w, h = x1-x0, y1-y0
            advance = round(font.getlength(char) * 16)
            index = len(bitmap)
            if w and h:
                im = Image.new("L", (w, h), 0)
                ImageDraw.Draw(im).text((-x0, -y0), char, font=font, fill=255, anchor="ls")
                pixels = [(v+8)//17 for v in im.tobytes()]
                for i in range(0, len(pixels), 2):
                    bitmap.append((pixels[i] << 4) | (pixels[i+1] if i+1 < len(pixels) else 0))
            glyphs.append(f"    {{.bitmap_index={index}, .adv_w={advance}, .box_w={w}, .box_h={h}, .ofs_x={x0}, .ofs_y={-y1}}}")
        name = "ui_font_clock_112" if size == 112 else f"ui_font_{size}"
        target = ROOT / f"src/ui/{name}.c"
        start = min(points)
        end = max(points)
        with target.open("w", encoding="utf-8", newline="\n") as out:
            out.write("/* Generated by scripts/build-ui-fonts.py; Noto Sans SC, SIL OFL 1.1. */\n#include \"ui_fonts.h\"\n")
            out.write("#if !LV_FONT_FMT_TXT_LARGE\n#error \"Chinese fonts require LV_FONT_FMT_TXT_LARGE=1\"\n#endif\n")
            out.write("static const uint8_t bitmap[] = {\n")
            for offset in range(0, len(bitmap), 24):
                out.write("    " + ",".join(f"0x{x:02x}" for x in bitmap[offset:offset+24]) + ",\n")
            out.write("};\nstatic const lv_font_fmt_txt_glyph_dsc_t glyphs[] = {\n" + ",\n".join(glyphs) + "\n};\n")
            out.write("static const uint16_t unicode[] = {\n")
            for offset in range(0, len(points), 24):
                out.write("    " + ",".join(str(cp-start) for cp in points[offset:offset+24]) + ",\n")
            out.write("};\nstatic const lv_font_fmt_txt_cmap_t cmaps[] = {{\n")
            out.write(f" .range_start={start}, .range_length={end-start+1}, .glyph_id_start=1, .unicode_list=unicode, .glyph_id_ofs_list=NULL, .list_length={len(points)}, .type=LV_FONT_FMT_TXT_CMAP_SPARSE_TINY\n}}}};\n")
            out.write("static lv_font_fmt_txt_glyph_cache_t cache;\nstatic lv_font_fmt_txt_dsc_t dsc = {\n .glyph_bitmap=bitmap, .glyph_dsc=glyphs, .cmaps=cmaps, .kern_dsc=NULL, .kern_scale=0, .cmap_num=1, .bpp=4, .kern_classes=0, .bitmap_format=0, .cache=&cache\n};\n")
            fallback = "&lv_font_montserrat_24" if size == 24 else "&ui_font_36" if size == 112 else "&ui_font_24"
            out.write(f"const lv_font_t {name} = {{\n .get_glyph_dsc=lv_font_get_glyph_dsc_fmt_txt, .get_glyph_bitmap=lv_font_get_bitmap_fmt_txt, .line_height={size+8}, .base_line=7, .subpx=LV_FONT_SUBPX_NONE, .underline_position=-3, .underline_thickness=2, .dsc=&dsc, .fallback={fallback}\n}};\n")
        result["fonts"].append({"size":size, "weight":600 if size == 112 else 400, "glyphs":len(points), "bitmap_bytes":len(bitmap), "source_bytes":target.stat().st_size})
        result["sha256"][target.relative_to(ROOT).as_posix()] = hashlib.sha256(target.read_bytes()).hexdigest()
        print(f"{name}: {len(points)} glyphs, {len(bitmap)} bitmap bytes")
    for item in (SOURCE, FONT_DIR / "OFL-NotoSansSC.txt"):
        result["sha256"][item.relative_to(ROOT).as_posix()] = hashlib.sha256(item.read_bytes()).hexdigest()
    manifest_path.write_text(json.dumps(result, ensure_ascii=False, indent=2)+"\n", "utf-8")


if __name__ == "__main__":
    main()
