#!/usr/bin/env python3
"""禁止新增按板固件目录。

开发板只由 boards/<芯片>/<开发板>/board.json 描述，产品只由
products/<产品>/product.json 描述。firmware/ 下只允许每个 SDK 的共享工程、
桌面仿真样例，以及迁移白名单中的遗留按板工程。白名单只能减少，不能增加。
"""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_ALLOWLIST = ROOT / "tools" / "firmware_layout_allowlist.txt"

# 每个 SDK 一份共享工程。Armino 共享工程上线后把 firmware/beken/app 留在这里即可。
SHARED_PROJECTS = (
    "firmware/esp-idf/app",
    "firmware/esp-idf/common",
    "firmware/linux/app",
    "firmware/linux/xiaotai-linux-sample",
    "firmware/win32/xiaotai-win32-sample",
    "firmware/beken/app",
    "firmware/byle/app",
    "firmware/openkit/app",
)
ALLOWED_FILES = frozenset({
    "firmware/AGENTS.md",
    "firmware/esp-idf/xiaotai_components.cmake",
})
ALLOWED_ROOTS = frozenset({
    "firmware/esp-idf",
    "firmware/beken",
    "firmware/byle",
    "firmware/openkit",
    "firmware/linux",
    "firmware/win32",
})

HINT = (
    "新开发板请写成 boards/<芯片>/<开发板>/board.json 清单，"
    "并配合 products/<产品>/product.json；"
    "不要新增 firmware/<SDK>/<芯片>/<开发板>/ 这类按板工程目录。"
    "迁移跟踪见 https://github.com/tangeai/xiaotai/issues/154 。"
)


def normalize(path: str) -> str:
    text = path.replace("\\", "/").strip()
    while text.startswith("./"):
        text = text[2:]
    return text.strip("/")


def parse_allowlist(text: str) -> list[str]:
    entries = []
    for raw in text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if line:
            entries.append(normalize(line))
    return entries


def load_allowlist(path: Path) -> list[str]:
    if not path.is_file():
        return []
    return parse_allowlist(path.read_text(encoding="utf-8"))


def allowlist_additions(previous: list[str], current: list[str]) -> list[str]:
    before = {normalize(item) for item in previous}
    return sorted({normalize(item) for item in current} - before)


def _is_under(path: str, parent: str) -> bool:
    return path == parent or path.startswith(parent + "/")


def allowed_trees(allowlist: list[str]) -> list[str]:
    return [normalize(item) for item in list(SHARED_PROJECTS) + list(allowlist)]


def is_allowed_dir(path: str, trees: list[str]) -> bool:
    name = normalize(path)
    if name == "firmware" or name in ALLOWED_ROOTS:
        return True
    for tree in trees:
        # 共享工程和白名单工程本身及其内部目录可以保留。
        if _is_under(name, tree):
            return True
        # 芯片层目录只作为这些工程的祖先存在，不能再挂新工程。
        if _is_under(tree, name):
            return True
    return False


def iter_firmware_dirs(root: Path) -> list[str]:
    firmware = root / "firmware"
    if not firmware.is_dir():
        return []
    found = ["firmware"]
    for path in sorted(firmware.rglob("*")):
        if path.is_dir():
            found.append(path.relative_to(root).as_posix())
    return found


def check_layout(root: Path, allowlist_path: Path | None = None) -> list[str]:
    allowlist = load_allowlist(allowlist_path or (root / "tools" / "firmware_layout_allowlist.txt"))
    trees = allowed_trees(allowlist)
    findings = []
    firmware = root / "firmware"
    if firmware.is_dir():
        for child in sorted(firmware.iterdir()):
            rel = child.relative_to(root).as_posix()
            if child.is_file() and rel not in ALLOWED_FILES:
                findings.append(f"{rel}: 不允许在 firmware/ 根下新增文件。{HINT}")
    for rel in iter_firmware_dirs(root):
        if rel == "firmware":
            continue
        if not is_allowed_dir(rel, trees):
            findings.append(f"{rel}: 不允许新增按板或其他未登记固件目录。{HINT}")
    return findings


def base_allowlist(root: Path, base: str, allowlist_rel: str) -> list[str] | None:
    try:
        text = subprocess.check_output(
            ["git", "-C", str(root), "show", f"{base}:{allowlist_rel}"],
            text=True,
            stderr=subprocess.DEVNULL,
        )
    except (OSError, subprocess.CalledProcessError):
        return None
    return parse_allowlist(text)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=str(ROOT))
    parser.add_argument("--allowlist", default="")
    parser.add_argument("--base", default="", help="比较白名单是否新增条目，例如 origin/3.0")
    args = parser.parse_args(argv)
    root = Path(args.root)
    allowlist_path = Path(args.allowlist) if args.allowlist else (root / "tools" / "firmware_layout_allowlist.txt")
    findings = check_layout(root, allowlist_path=allowlist_path)
    if args.base:
        previous = base_allowlist(root, args.base, "tools/firmware_layout_allowlist.txt")
        if previous is not None:
            added = allowlist_additions(previous, load_allowlist(allowlist_path))
            for item in added:
                findings.append(f"{item}: 迁移白名单只能减少，不能新增。{HINT}")
    if findings:
        sys.stderr.write("固件目录检查失败：\n")
        for item in findings:
            sys.stderr.write(f"  {item}\n")
        return 1
    print("固件目录检查通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
