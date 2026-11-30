#!/usr/bin/env python3
"""Apply the XiaoTai wiring to a Byle SDK checkout, idempotently.

The Byle SDK has no per-app project file: sources, include paths and libraries
come from three generated makefiles. This script adds four marked include
blocks (the only SDK-side edits) and removes the experimental xiaotai_tirtc
probe mount so the product app owns the TiRTC libraries.

Usage:
    python tools/sdk_patch.py --sdk F:/tangework/byle_ai_audio_ui_sdk [--check]
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

INC = "../apps/bylesdk/xiaotai_app/firmware/byle/br28/ace86s-xiaotai/app"

BLOCKS = {
    "build/genFileList.c": (
        "/* XIAOTAI-APP-BEGIN */\n"
        "#if XIAOTAI_APP_EN\n"
        f'#include "{INC}/filelist.inc"\n'
        "#endif\n"
        "/* XIAOTAI-APP-END */\n"
    ),
    "build/include_dir.c": (
        "/* XIAOTAI-APP-BEGIN */\n"
        "#if XIAOTAI_APP_EN\n"
        f'#include "{INC}/include_dir.inc"\n'
        "#endif\n"
        "/* XIAOTAI-APP-END */\n"
    ),
    "build/include_lib.c": (
        "/* XIAOTAI-APP-BEGIN */\n"
        "#if XIAOTAI_APP_EN\n"
        f'#include "{INC}/include_lib.inc"\n'
        "#endif\n"
        "/* XIAOTAI-APP-END */\n"
    ),
    "src/byle_studio_cfg.h": (
        "\n/* XIAOTAI-APP-BEGIN */\n"
        f'#include "{INC}/cfg.inc"\n'
        "/* XIAOTAI-APP-END */\n"
    ),
}


def patch_file(path: Path, block: str, check: bool) -> bool:
    text = path.read_text(encoding="utf-8", errors="surrogateescape")
    if "XIAOTAI-APP-BEGIN" in text:
        return True
    if check:
        print(f"missing patch: {path}")
        return False
    if path.name in ("genFileList.c", "include_dir.c", "include_lib.c"):
        lines = text.splitlines(keepends=True)
        index = 0
        for i, line in enumerate(lines[:10]):
            if line.strip().startswith("#include"):
                index = i + 1
        lines.insert(index, "\n" + block)
        text = "".join(lines)
    else:
        text = text + "\n" + block
    path.write_text(text, encoding="utf-8", errors="surrogateescape")
    print(f"patched {path}")
    return True


def remove_old_probe(sdk: Path, check: bool) -> bool:
    ok = True
    for rel in ("build/genFileList.c", "build/include_lib.c", "build/include_dir.c"):
        path = sdk / rel
        text = path.read_text(encoding="utf-8", errors="surrogateescape")
        if "xiaotai_tirtc" not in text:
            continue
        if check:
            print(f"old xiaotai_tirtc mount still present: {path}")
            ok = False
            continue
        kept = "".join(line for line in text.splitlines(keepends=True)
                       if "xiaotai_tirtc" not in line)
        path.write_text(kept, encoding="utf-8", errors="surrogateescape")
        print(f"removed old xiaotai_tirtc references from {path}")
    return ok


def patch_bool_typedef(sdk: Path, check: bool) -> bool:
    """Allow modern C sources (stdbool.h) and the SDK's bool typedef to coexist.

    cpu.h defines ``typedef unsigned char u8, bool, BOOL;``. If a translation
    unit includes stdbool.h first, ``bool`` is a macro and the typedef fails to
    parse. Keep the SDK typedef only when stdbool did not provide bool.
    """
    path = sdk / "include_lib/driver/cpu/br28/asm/cpu.h"
    text = path.read_text(encoding="utf-8", errors="surrogateescape")
    if "typedef unsigned char u8, BOOL;" in text:
        return True
    if check:
        print(f"missing stdbool-compatible bool typedef: {path}")
        return False
    old = "typedef unsigned char   \t\tu8, bool, BOOL;"
    new = ("typedef unsigned char u8, BOOL;\n"
           "#ifndef bool\n"
           "typedef unsigned char bool;\n"
           "#endif")
    if old not in text:
        print(f"error: cannot locate bool typedef in {path}", file=sys.stderr)
        return False
    path.write_text(text.replace(old, new, 1), encoding="utf-8",
                    errors="surrogateescape")
    print(f"patched {path}")
    return True


def remove_opus_file_io_libs(sdk: Path, check: bool) -> bool:
    """Drop the JieLi file-IO Opus libs that duplicate lib_opus_byle.a.

    XiaoTai uses the standard Opus API from apps/bylesdk/audio_app/
    lib_opus_byle.a. Linking cpu/br28/liba/opus_enc_lib.a and opus_dec_lib.a
    as well produces duplicate opus_encode/opus_decode definitions.
    """
    path = sdk / "build/include_lib.c"
    text = path.read_text(encoding="utf-8", errors="surrogateescape")
    if "lib_opus_byle.a" in text:
        return True
    if check:
        print(f"SDK Opus file-IO libs still linked: {path}")
        return False
    lines = text.splitlines(keepends=True)
    output = []
    index = 0
    changed = False
    while index < len(lines):
        if "opus_enc_lib.a" in lines[index]:
            if output and "LFLAGS" in output[-1]:
                output.pop()
            index += 1
            if index < len(lines) and "opus_dec_lib.a" in lines[index]:
                index += 1
            output.append("\t/* XiaoTai: standard Opus from "
                          "apps/bylesdk/audio_app/lib_opus_byle.a */\n")
            changed = True
            continue
        output.append(lines[index])
        index += 1
    if changed:
        path.write_text("".join(output), encoding="utf-8",
                        errors="surrogateescape")
        print(f"removed JieLi Opus file-IO libs from {path}")
    return changed


CONFIG_EDITS = {
    "src/tool_ai_define.h": {
        "BYLE_AI_EN": "0",
        "TCFG_JOYINSIDE_API_EN": "0",
        "JD_IOT_EN": "0",
        "TCFG_KWS_AI_WAKEUP_KEYWORD_ENABLE": "0",
    },
    "src/tool_bylesdk_define.h": {
        "BYLE_APP_ENABLE": "0",
    },
    "apps/bylesdk/byle_cfg.h": {
        "BYLE_APP_ENABLE": "0",
    },
}


def apply_product_config(sdk: Path, check: bool) -> bool:
    """Keep the Byle cloud AI/app off while leaving KWS enabled.

    These are product-profile switches, not library patches: BYLE_AI_EN=0
    removes JoyInside/DeepSeek/TTS, BYLE_APP_ENABLE=0 removes the phone app,
    and TCFG_KWS_AI_WAKEUP_KEYWORD_ENABLE=0 stops the SDK from acting on the
    wake word. KWS itself stays on (BYLE_KWS_ASR_EN).
    """
    ok = True
    for relative, values in CONFIG_EDITS.items():
        path = sdk / relative
        text = path.read_text(encoding="utf-8", errors="surrogateescape")
        changed = False
        for name, value in values.items():
            pattern = re.compile(rf"(^#define\s+{name}\s+)(\S+)", re.MULTILINE)
            match = pattern.search(text)
            if match is None:
                print(f"missing {name} in {path}")
                ok = False
                continue
            if match.group(2) == value:
                continue
            if check:
                print(f"{path}: {name}={match.group(2)} (expected {value})")
                ok = False
                continue
            text = text[:match.start(2)] + value + text[match.end(2):]
            changed = True
        if changed:
            path.write_text(text, encoding="utf-8",
                            errors="surrogateescape")
            print(f"patched {path}")
    return ok


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--sdk", required=True, type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    if not (args.sdk / "Makefile").is_file():
        print(f"error: not a Byle SDK: {args.sdk}", file=sys.stderr)
        return 2
    ok = True
    for rel, block in BLOCKS.items():
        ok = patch_file(args.sdk / rel, block, args.check) and ok
    ok = remove_old_probe(args.sdk, args.check) and ok
    ok = patch_bool_typedef(args.sdk, args.check) and ok
    ok = remove_opus_file_io_libs(args.sdk, args.check) and ok
    ok = apply_product_config(args.sdk, args.check) and ok
    return 0 if ok else 1


if __name__ == "__main__":
    raise SystemExit(main())
