#!/usr/bin/env python3
"""Linux（POSIX）原生最小样例：一条命令在 Linux 或 WSL 上编译并自检。

先用 tools/generate_3_0_config.py 从样例的虚拟板和共享产品清单（products/companion/product.json）
生成配置头，再用系统的 C 编译器（cc，或 --cc / CC 指定）把 port/host（POSIX 线程、内存存储）+ port/common
+ common/framework、common/json、离线云服务回环、core/media、core/call、core/ai_chat、
core/protocol、core/contacts、core/desk、core/live、core/bridge、app/desk_console 和样例编成一个程序，按与 Windows 样例同一份脚本核对输出
（tools/run_win_sample.py 的 STEPS）：开头核对清单生成的产品、板和需求位，20 步由真实 JSON 协议帧驱动 AI 字幕
与来电仲裁（含 PCMA 8k 媒体回环、畸形帧与未知情绪词被拒、设备档案帧），后 6 步核对实时状态。

    python3 tools/run_linux_sample.py            # 自动核对
    python3 tools/run_linux_sample.py --play     # 编好后手动输入命令
    python3 tools/run_linux_sample.py --keep DIR # 把程序留在 DIR

新芯片移植的起点：这个程序只用到 port/contract.json 里登记的移植函数（tools/check_port_contract.py）。"""
from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import generate_3_0_config as manifest  # noqa: E402
import run_win_sample as sample  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SAMPLE = ROOT / "firmware" / "linux" / "xiaotai-linux-sample"
MANIFEST = SAMPLE / "manifest"
BOARD_ID = "linux-virtual-v3"
PORT = ROOT / "port"
# 与 Windows 样例相同的层；端口只用 port/host，不要 port/win32 的兼容头。
LAYERS = (sample.FRAMEWORK, sample.JSON, sample.MEDIA, sample.CALL, sample.AI_CHAT, sample.INTERCOM, sample.PROTOCOL,
          sample.CONTACTS, sample.CLOUD, sample.DESK, sample.BRIDGE, sample.CONSOLE)
INCLUDES = [PORT / "include", PORT / "host" / "include", PORT / "common", sample.FRAMEWORK / "internal",
            *[layer / "include" for layer in LAYERS], sample.API / "include", sample.AT_INCLUDE,
            SAMPLE / "generated"]
FLAGS = [sample.OFFLINE_FLAG, "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function",
         "-Wno-unused-parameter", "-Wno-missing-field-initializers", "-DXIAOTAI_CLOCK_TEST_CONTROLS=1", "-pthread"]


def sources() -> list[Path]:
    files = [PORT / "host" / f"{name}.c" for name in sample.PORT_HOST]
    files += [PORT / "common" / f"{name}.c" for name in sample.PORT_COMMON]
    for layer in LAYERS:
        files += sorted((layer / "src").glob("*.c"))
    files += sample.LIVE_SOURCES
    files += sample.API_SOURCES
    files.append(sample.AT_DIAG)
    files += sample.DESK_APP
    files.append(SAMPLE / "main" / "main.c")
    return files


def build(compiler: str, exe: Path) -> str | None:
    command = [compiler, *FLAGS, *[f"-I{path}" for path in INCLUDES], *map(str, sources()), "-o", str(exe), "-lm"]
    result = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if result.returncode != 0:
        return (result.stderr or result.stdout)[-4000:] or f"{compiler} 退出码 {result.returncode}"
    return None


def generate() -> tuple[str | None, str]:
    """从清单生成配置头；返回（问题，开机时应打印的清单行）。"""
    try:
        board = MANIFEST / BOARD_ID / "board.json"
        product = ROOT / manifest.COMPANION
        manifest.run(ROOT, board, product,
                     SAMPLE / "generated", check=False)
    except manifest.ConfigError as exc:
        return f"清单不合格：{exc}", ""
    header = (SAMPLE / "generated" / manifest.HEADER_NAME).read_text(encoding="utf-8")
    mask = int(re.search(r"XIAOTAI_PRODUCT_NEEDS_MASK\s+0x([0-9A-F]+)u", header).group(1), 16)
    facts = manifest.read_json(board)
    return None, (f"manifest: product {product.parent.name} on board {facts['id']}, "
                  f"tier {facts['tier']}, needs 0x{mask:08X}")


def main(argv: list[str]) -> int:
    sample.utf8_output()
    parser = argparse.ArgumentParser(description="小钛 3.0 Linux（POSIX）原生最小样例")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"), help="C 编译器（默认 CC 或 cc）")
    parser.add_argument("--play", action="store_true", help="编好后交给你手动输入命令")
    parser.add_argument("--keep", type=Path, help="把程序留在这个目录")
    args = parser.parse_args(argv)
    if sys.platform == "win32":
        print("这个样例在 Linux 或 WSL 上跑；Windows 请用 tools/run_win_sample.py")
        return 2
    if not shutil.which(args.cc):
        print(f"缺编译器 {args.cc}：先装 build-essential（或用 --cc 指定）")
        return 2
    problem, expected_manifest = generate()
    if problem:
        print(f"FAIL：{problem}")
        return 1
    with tempfile.TemporaryDirectory(prefix="xiaotai-linux-") as tmp:
        exe = Path(tmp) / "xiaotai-linux-sample"
        problem = build(args.cc, exe)
        if problem:
            print(f"FAIL：编译失败\n{problem}")
            return 1
        if args.keep:
            args.keep.mkdir(parents=True, exist_ok=True)
            shutil.copy2(exe, args.keep / exe.name)
        if args.play:
            return subprocess.run([str(exe)]).returncode
        return sample.check(exe, expected_manifest)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
