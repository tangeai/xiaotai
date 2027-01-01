#!/usr/bin/env python3
"""GitHub 关卡共用逻辑：受保护路径、提交卫生（密钥与二进制）。

公开头与实现混提时失败，审批由 CODEOWNERS 把关。
提交卫生检查发现密钥或未登记二进制时失败。
只用 Python 3 标准库。
"""

from __future__ import annotations

import argparse
import difflib
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import BinaryIO, Callable

ROOT = Path(__file__).resolve().parents[1]

# 框架与契约路径。实现目录不在此列；审批靠 CODEOWNERS，公开头另查混提。
PROTECTED_GLOBS = (
    "hal/include/**",
    "port/include/**",
    "port/contract.json",
    "common/*/include/**",
    "net/include/**",
    "core/media/include/xiaotai/**",
    "net/api/include/xiaotai/**",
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
    "tools/3_0_policy.json",
    "tools/arch_metrics.py",
    "tools/arch_metrics_thresholds.json",
    "AGENTS.md",
    "**/AGENTS.md",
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
    ".zip", ".tar", ".tgz", ".7z", ".rar",
)

# 这六个存量库没有独立的摘要清单，固定 3.0 基线 a995c0d7 的逐文件 SHA-256。
H264_ROOT = ("firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c/components/"
             "espressif__esp_h264/sw/libs/")
H264_SHA256 = {
    H264_ROOT + "esp32p4/libopenh264.a": "b4dee17a1f3ff380b4281644da5dd952b27568e13c1dd5a1751c51aba102de0e",
    H264_ROOT + "esp32p4/libtinyh264.a": "c16f0110665889b2477fabb151ad3631833be47a846c0d6cc7f284cce235ff1e",
    H264_ROOT + "esp32s3/libopenh264.a": "4c1dc3dcc7da9e8e8db22c8fc7ac1bce26bb9ba6f7419612bed96c69b4f7fb38",
    H264_ROOT + "esp32s3/libtinyh264.a": "575e7de26c03ada3f1fa29ba64e66a6682cf09b45012d92c027285b86c2a6ed8",
    H264_ROOT + "esp32s31/libopenh264.a": "4eaf49840db2d214e7ab1900bbd39ab54c571cd31bd513068365350f642d6c28",
    H264_ROOT + "esp32s31/libtinyh264.a": "189401a880cadee0080ca7621ddc1fd5a0ed7e2501b8e367b782fbdf1f61b761",
}
BK_LIBRARY = "platforms/beken/third_party/tirtc/lib/libTiRTC.a"
REGISTERED_LIBRARIES = frozenset({
    *H264_SHA256,
    BK_LIBRARY,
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


PUBLIC_INCLUDES = tuple(_glob_to_re(pattern) for pattern in PROTECTED_GLOBS if "/include/" in pattern)


def is_public_header(name: str) -> bool:
    return name.endswith((".h", ".hpp", ".hh", ".hxx")) and (
        "/include/xiaotai/" in name or any(regex.match(name) for regex in PUBLIC_INCLUDES)
    )


def is_protected_path(path: str) -> bool:
    name = normalize(path)
    return is_public_header(name) or any(regex.match(name) for regex in _COMPILED_GLOBS)


def is_contract_test(name: str) -> bool:
    return (name.startswith("tests/") or
            ("/tests/" in name and not re.search(r"/(?:src|include|internal)/tests/", name)) or
            bool(re.search(r"/src/[^/]+_test\.(?:c|cc|cpp|cxx)$", name)))


def contract_registration(root: Path, base: str, worktree: bool) -> bool:
    """检查实际增删行，允许语法编译命令和现有编译数组中的测试文件。"""
    def version(ref):
        result = subprocess.run(["git", "show", f"{ref}:tools/check.sh"], cwd=root,
                                capture_output=True, text=True, encoding="utf-8")
        return result.stdout.splitlines()

    ancestor = subprocess.check_output(
        ["git", "merge-base", base, "HEAD"], cwd=root, text=True, encoding="utf-8"
    ).strip()
    path = root / "tools/check.sh"
    if worktree and not path.is_file():
        return False
    current = path.read_text(encoding="utf-8").splitlines() if worktree else version("HEAD")
    for change in difflib.ndiff(version(ancestor), current):
        if change[:2] not in ("+ ", "- "):
            continue
        line = change[2:].strip()
        if not line or line.startswith("#"):
            continue
        if not re.fullmatch(r'(?:(?:cc|c\+\+|gcc|clang) [\w $.{}/"+=-]*-fsyntax-only )?'
                            r'(?:"?\$repo_dir/[\w./-]+/(?:tests/[\w./-]+|src/\w+_test)\.c"?\s*)+\)?', line):
            return False
    return True


def public_header_conflicts(paths: list[str], *, root=None, base=None, worktree=False) -> list[str]:
    names = {normalize(path) for path in paths if path.strip()}
    headers = {p for p in names if is_public_header(p)}
    if not headers:
        return []
    allowed = {"tools/3_0_header_layers.json", "tools/3_0_boundary_exceptions.json",
               "tools/check_3_0_boundaries.py", "tools/check.sh"}
    if "tools/check.sh" in names and base and not contract_registration(root, base, worktree):
        allowed.remove("tools/check.sh")
    return sorted(p for p in names - headers - allowed
                  if not p.startswith("docs/") and not is_contract_test(p))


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
    filename = name.rsplit("/", 1)[-1].lower()
    if not filename.endswith(BINARY_SUFFIXES) and ".tar." not in filename:
        return []
    state = "已跟踪" if tracked else "新增"
    return [f"{name}: {state}的二进制文件未登记允许清单"]


def library_sha256(path: str, read_text: Callable[[str], str]) -> str:
    """仅接受指定路径的唯一登记值。由调用方选择工作树或受信基线作为清单来源。"""
    if path in H264_SHA256:
        return H264_SHA256[path]
    if path not in REGISTERED_LIBRARIES:
        raise ValueError("未登记的静态库")
    directory = path.removesuffix("/lib/libTiRTC.a")
    if path == BK_LIBRARY:
        sources = json.loads(read_text("net/rtc/sources.json"))
        matches = [entry["files"]["lib/libTiRTC.a"] for entry in sources["vendored"]
                   if entry["origin_path"] == directory]
    else:
        sums = read_text(directory + "/SHA256SUMS.txt")
        matches = re.findall(r"(?m)^([0-9a-f]{64})[ \t]+lib/libTiRTC\.a$", sums)
    if len(matches) != 1 or not re.fullmatch("[0-9a-f]{64}", matches[0]):
        raise ValueError("静态库摘要缺失、重复或格式不正确")
    return matches[0]


def scan_library(path: str, content: BinaryIO, read_text: Callable[[str], str]) -> list[str]:
    digest = hashlib.sha256()
    for chunk in iter(lambda: content.read(1024 * 1024), b""):
        digest.update(chunk)
    try:
        expected = library_sha256(path, read_text)
    except (OSError, KeyError, ValueError, TypeError, subprocess.CalledProcessError):
        return [f"{path}: 无法核对登记的 SHA-256"]
    if digest.hexdigest() != expected:
        return [f"{path}: 静态库 SHA-256 与登记值不符"]
    return []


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
        if rel in REGISTERED_LIBRARIES and full.is_file() and not full.is_symlink():
            with full.open("rb") as content:
                findings.extend(scan_library(rel, content, lambda p: (root / p).read_text(encoding="utf-8")))
            continue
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


DEFAULT_BASELINE = "origin/3.1"


def trusted_remote_ref(root: Path) -> str | None:
    """只自动选择受保护的远端跟踪分支，避免同名本地分支或标签冒充基线。"""
    if not (root / ".git").exists():
        return None
    target = os.environ.get("GITHUB_BASE_REF")
    if not target and os.environ.get("GITHUB_EVENT_NAME") == "push":
        target = os.environ.get("GITHUB_REF", "").removeprefix("refs/heads/")
    candidates = [DEFAULT_BASELINE, "origin/main"]
    if target in ("3.1", "main", "3.0"):
        candidates.insert(0, f"origin/{target}")
    for remote in dict.fromkeys(candidates):
        ref = f"refs/remotes/{remote}"
        if subprocess.run(["git", "-C", str(root), "show-ref", "--verify", "--quiet", ref]).returncode == 0:
            return ref
    return None


def changed_files_from_git(root: Path, base: str) -> list[str]:
    output = subprocess.check_output(
        ["git", "-C", str(root), "diff", "--no-renames", "--name-only", "-z", f"{base}...HEAD"],
    )
    return [path.decode("utf-8", "surrogateescape") for path in output.split(b"\0") if path]


def run_protected_cli(argv: list[str] | None = None) -> tuple[int, str]:
    parser = argparse.ArgumentParser(description="列出改动中的受保护路径并拒绝公开头混提。")
    parser.add_argument("--changed-files", help="每行一个相对路径的文件")
    parser.add_argument("--base", help="与 HEAD 比较的基线，例如 origin/3.1")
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
        lines.append("受保护路径改动（须由代码所有者审批）：")
        lines.extend(found)
        conflicts = public_header_conflicts(paths, root=root, base=args.base)
        if conflicts:
            lines.append("公开头须独立提交，请拆出以下文件：")
            lines.extend(conflicts)
            return 1, "\n".join(lines) + "\n"
    else:
        lines.append("本次改动未触及受保护路径。")
    return 0, "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    code, output = run_protected_cli(argv)
    sys.stdout.write(output)
    return code


if __name__ == "__main__":
    raise SystemExit(main())
