#!/usr/bin/env python3
"""GitHub 关卡共用逻辑：受保护路径、提交卫生（密钥与二进制）。

受保护路径改动只报告、不失败，审批由 CODEOWNERS 把关。
提交卫生检查发现密钥或未登记二进制时失败。
只用 Python 3 标准库。
"""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# 框架与契约路径。实现目录不在此列；审批靠 CODEOWNERS，本检查只打标签。
PROTECTED_GLOBS = (
    "hal/include/**",
    "port/include/**",
    "port/contract.json",
    "common/*/include/**",
    "net/include/**",
    "core/media/include/xiaotai/**",
    "net/api/include/xiaotai/cloud_service.h",
    "net/api/include/xiaotai/cloud_media_bridge.h",
    "hal/drivers/**/include/**",
    "boards/schema/**",
    "docs/framework/architecture/**",
    "docs/framework/chip-interface.md",
    "docs/framework/porting-new-chip.md",
    "docs/framework/分层目录与Agent-Skill协作框架.md",
    "docs/adr/**",
    "docs/collaboration.md",
    "docs/licensing.md",
    "docs/licensing.en.md",
    ".github/**",
    "CODEOWNERS",
    "tools/check.sh",
    "tools/check*.py",
    "tools/github_guardrails.py",
    "tools/firmware_layout_allowlist.txt",
    "tools/3_0_header_layers.json",
    "tools/3_0_boundary_exceptions.json",
    "AGENTS.md",
    "**/AGENTS.md",
    "README.3.0.md",
    "LICENSE",
    "DCO",
    "THIRD_PARTY.md",
    "THIRD_PARTY.en.md",
    "**/third_party/**",
    "**/vendor/**",
    "skills/**",
    "app/contract/**",
    "docs/framework/ui-contract/**",
    "**/ui.contract.json",
    "**/ui_contract.idl",
    "**/ui-contract.idl",
    "net/rtc/sources.json",
)

BINARY_SUFFIXES = (
    ".a", ".so", ".lib", ".dll", ".dylib", ".o", ".obj", ".bin", ".exe", ".elf", ".pyc",
    ".zip", ".tar", ".tar.gz", ".tgz", ".tar.xz", ".tar.bz2", ".7z", ".rar",
)

# 仓库里已经随第三方组件或 2.x 存量入库、且另有来源与哈希核对的库。
ALLOWED_BINARIES = frozenset({
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32p4/libopenh264.a",
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32p4/libtinyh264.a",
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32s3/libopenh264.a",
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32s3/libtinyh264.a",
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32s31/libopenh264.a",
    "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/espressif__esp_h264/sw/libs/esp32s31/libtinyh264.a",
    "platforms/beken/third_party/tirtc/lib/libTiRTC.a",
    "platforms/esp-idf/third_party/tirtc/esp32p4/rev-ge3-idf6.1.1/lib/libTiRTC.a",
    "platforms/esp-idf/third_party/tirtc/esp32p4/rev-lt3-idf6.1.1/lib/libTiRTC.a",
    "platforms/esp-idf/third_party/tirtc/esp32s3/lib/libTiRTC.a",
})

SECRET_PATTERNS = (
    ("私钥", re.compile(r"-----BEGIN (?:RSA |OPENSSH |EC |DSA |ENCRYPTED )?PRIVATE KEY-----")),
    ("GitHub token", re.compile(r"\b(?:ghp|gho|ghu|ghs|ghr)_[A-Za-z0-9]{36,}\b")),
    ("GitHub PAT", re.compile(r"\bgithub_pat_[A-Za-z0-9_]{20,}\b")),
    ("AWS access key", re.compile(r"\bAKIA[0-9A-Z]{16}\b")),
    ("Slack token", re.compile(r"\bxox[baprs]-[A-Za-z0-9-]{10,}\b")),
)

FORBIDDEN_NAMES = {".env", "id_rsa", "id_ed25519", "id_ecdsa", "credentials.json"}


def normalize(path: str) -> str:
    text = path.replace("\\", "/").strip()
    while text.startswith("./"):
        text = text[2:]
    return text.lstrip("/")


def _glob_to_re(pattern: str) -> re.Pattern[str]:
    parts: list[str] = []
    i = 0
    while i < len(pattern):
        if pattern.startswith("**/", i):
            parts.append("(?:.*/)?")
            i += 3
        elif pattern.startswith("**", i):
            parts.append(".*")
            i += 2
        elif pattern[i] == "*":
            parts.append("[^/]*")
            i += 1
        elif pattern[i] == "?":
            parts.append("[^/]")
            i += 1
        else:
            parts.append(re.escape(pattern[i]))
            i += 1
    return re.compile("^" + "".join(parts) + "$")


_COMPILED_GLOBS = tuple(_glob_to_re(pattern) for pattern in PROTECTED_GLOBS)


def _glob_match(path: str, pattern: str) -> bool:
    return _glob_to_re(pattern).match(path) is not None


def is_protected_path(path: str) -> bool:
    name = normalize(path)
    if not name:
        return False
    return any(regex.match(name) for regex in _COMPILED_GLOBS)


def protected_changes(paths: list[str]) -> list[str]:
    found = sorted({normalize(path) for path in paths if is_protected_path(path)})
    return found


def scan_text(path: str, text: str) -> list[str]:
    findings = []
    name = Path(normalize(path)).name
    if name in FORBIDDEN_NAMES or name.startswith(".env."):
        findings.append(f"{normalize(path)}: 禁止提交凭证或环境文件")
    for lineno, line in enumerate(text.splitlines(), 1):
        for label, regex in SECRET_PATTERNS:
            if regex.search(line):
                findings.append(f"{normalize(path)}:{lineno}: 含{label}")
    return findings


def scan_binary_path(path: str, *, tracked: bool) -> list[str]:
    name = normalize(path)
    if not name.lower().endswith(BINARY_SUFFIXES):
        return []
    if path in ALLOWED_BINARIES:
        return []
    state = "已跟踪" if tracked else "新增"
    return [f"{name}: {state}的二进制文件未登记允许清单"]


def _read_text(path: Path) -> str | None:
    try:
        data = path.read_bytes()
    except OSError:
        return None
    if b"\0" in data[:8192]:
        return None
    return data.decode("utf-8", errors="replace")


def scan_paths(root: Path, paths: list[str]) -> list[str]:
    findings: list[str] = []
    for rel in paths:
        name = normalize(rel)
        full = root / name
        findings.extend(scan_binary_path(name, tracked=True))
        if not full.is_file():
            continue
        text = _read_text(full)
        if text is None:
            continue
        findings.extend(scan_text(name, text))
    return findings


def tracked_files(root: Path) -> list[str]:
    try:
        output = subprocess.check_output(
            ["git", "-C", str(root), "ls-files", "-z"],
            text=False,
        )
    except (OSError, subprocess.CalledProcessError):
        files = []
        for path in root.rglob("*"):
            if path.is_file() and ".git" not in path.parts:
                files.append(path.relative_to(root).as_posix())
        return files
    return [item.decode("utf-8") for item in output.split(b"\0") if item]


def scan_repository(root: Path) -> list[str]:
    return scan_paths(root, tracked_files(root))


def changed_files_from_git(root: Path, base: str) -> list[str]:
    output = subprocess.check_output(
        ["git", "-C", str(root), "diff", "--no-renames", "--name-only", "-z", f"{base}...HEAD"],
    )
    return [path.decode("utf-8", "surrogateescape") for path in output.split(b"\0") if path]


def run_protected_cli(argv: list[str] | None = None) -> tuple[int, str]:
    parser = argparse.ArgumentParser(description="列出改动中的受保护路径；本检查不失败。")
    parser.add_argument("--changed-files", help="每行一个相对路径的文件")
    parser.add_argument("--base", help="与 HEAD 比较的基线，例如 origin/3.0")
    parser.add_argument("--root", default=str(ROOT))
    args = parser.parse_args(argv)
    root = Path(args.root)
    if args.changed_files:
        paths = Path(args.changed_files).read_text(encoding="utf-8").splitlines()
    elif args.base:
        paths = changed_files_from_git(root, args.base)
    else:
        parser.error("需要 --changed-files 或 --base")
    found = protected_changes(paths)
    lines = []
    if found:
        lines.append("受保护路径改动（检查不失败，须由代码所有者审批）：")
        lines.extend(found)
    else:
        lines.append("本次改动未触及受保护路径。")
    return 0, "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    code, output = run_protected_cli(argv)
    sys.stdout.write(output)
    return code


if __name__ == "__main__":
    raise SystemExit(main())
