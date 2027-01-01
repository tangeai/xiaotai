#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""统一一键本地 PR 自查入口（纯 Python 3 标准库，无外部依赖）。

在 git push / gh pr create 之前拦截高频低级错误与架构红线：
  1. 基线同步与合并冲突预检（落后提交数 + git merge-tree --write-tree）
  2. 逐提交历史卫生 + DCO 签署 + 空白/冲突标记 + Refs 规范
  3. 受保护路径检查（interface-change 标签提示 + 混改预警）
  4. 公开文档红线静态扫描（tools/check_docs_redlines.py）
  5. 跨平台内存与 C 静态护栏（生产裸堆、XIAOTAI_MEM_BULK 内嵌内核同步对象、无 PSRAM 栈分档提示）
  6. 测试缩水检测与 JSON Schema 尾随换行陷阱检测
  7. 板卡命名与裁剪矩阵联动检测（board.json ID 命名提醒、build.py --validate、generate_3_0_config.py）
  8. 既有核心门禁（3.0 分层边界、固件目录布局、第三方许可，--full 追加全量测试与 check.sh）
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(Path(__file__).resolve().parent))
import github_guardrails as gates  # noqa: E402

STATUS_PASS = "PASS"
STATUS_WARN = "WARN"
STATUS_FAIL = "FAIL"
STATUS_SKIP = "SKIP"

ANSI = {
    STATUS_PASS: "\033[32m",
    STATUS_WARN: "\033[33m",
    STATUS_FAIL: "\033[31m",
    STATUS_SKIP: "\033[36m",
    "RESET": "\033[0m",
    "BOLD": "\033[1m",
}

STATUS_LABEL = {
    STATUS_PASS: "通过",
    STATUS_WARN: "警告",
    STATUS_FAIL: "失败",
    STATUS_SKIP: "跳过",
}

PORTABLE_C_PREFIXES = ("app/", "core/", "net/", "hal/", "common/")
IMPL_PREFIXES = ("app/", "core/", "net/", "hal/", "port/", "firmware/", "boards/", "products/", "common/")
STRICT_SPLIT_PROTECTED_PREFIXES = (
    "skills/",
    "docs/framework/architecture/",
    "docs/adr/",
    "port/include/",
    "hal/include/",
    "app/contract/",
)

RAW_HEAP_RE = re.compile(r"(?<![A-Za-z0-9_.>])(?:malloc|calloc|realloc|free)\s*\(")
BULK_ALLOC_RE = re.compile(r"\bxiaotai_mem_(?:alloc|calloc|aligned)\s*\(")
SIZEOF_TYPE_RE = re.compile(r"\bsizeof\s*\(\s*(?:struct\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\)")
SIZEOF_DEREF_RE = re.compile(r"\bsizeof\s*\(\s*\*\s*([A-Za-z_][A-Za-z0-9_>.-]*)\s*\)")
LOCAL_INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"', re.MULTILINE)
KERNEL_SYNC_RE = re.compile(
    r"\b(xiaotai_mutex_t|xiaotai_signal_t|xiaotai_queue_t|xiaotai_events_t|xiaotai_critical_t)\b"
)
ATOMIC_FIELD_RE = re.compile(r"\b(atomic_[a-z0-9_]+|_Atomic)\b")
STACK_BYTES_NUM_RE = re.compile(r"\.stack_bytes\s*=\s*(\d+)[uU]?\b")

CLOSING_ISSUE_RE = re.compile(r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s+#\d+", re.IGNORECASE)
REFS_ISSUE_RE = re.compile(r"(?:\bRefs\s+#\d+|#\d+)", re.IGNORECASE)

UNHYPHENATED_ESP_CHIP_RE = re.compile(
    r"(?:^|[-_])(esp32(?:s2|s3|s31|c2|c3|c6|h2|p4))(?:$|[-_])", re.IGNORECASE
)
BOARD_TOOLING_TRIGGERS = (
    "boards/",
    "products/",
    "tools/firmware/board_",
    "tools/firmware/product_build.py",
    "tools/firmware/product_registry.py",
    "tools/generate_3_0_config.py",
)

MATRIX_TEST_SCRIPTS = (
    "boards/schema/test_bk7258.py",
    "boards/schema/test_br28.py",
    "boards/schema/test_esp32p4.py",
    "tools/tests/test_board_registry.py",
    "tools/tests/test_generate_3_0_config.py",
    "tools/tests/test_product_registry.py",
    "tools/tests/test_expander_wiring.py",
)

HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")

TEST_DEF_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"^\s*def\s+(test_[A-Za-z0-9_]*)\s*\("),
    re.compile(r"^\s*(?:static\s+)?void\s+(test_[A-Za-z0-9_]*)\s*\("),
    re.compile(r"^\s*(?:TEST|TEST_F|TEST_P|RUN_TEST)\s*\(([^)]*)\)"),
)
TEST_ASSERT_PY_RE = re.compile(r"\b(?:self\.assert[A-Za-z0-9_]*|assert)\b")
TEST_ASSERT_C_RE = re.compile(r"\b(?:assert|ASSERT_[A-Za-z0-9_]*|EXPECT_[A-Za-z0-9_]*|TEST_ASSERT[A-Za-z0-9_]*|CHECK)\s*\(")
SCHEMA_PATTERN_RE = re.compile(r'"pattern"\s*:\s*"((?:\\.|[^"\\])*)"')


@dataclass
class CheckResult:
    id: str
    name: str
    status: str
    summary: str
    details: list[str] = field(default_factory=list)
    fix: str = ""

    def to_dict(self) -> dict[str, object]:
        return {
            "id": self.id,
            "name": self.name,
            "status": self.status,
            "summary": self.summary,
            "details": self.details,
            "fix": self.fix,
        }


def normalize(path: str) -> str:
    text = path.replace("\\", "/").strip()
    if len(text) >= 2 and text[0] == '"' and text[-1] == '"':
        text = text[1:-1]
    while text.startswith("./"):
        text = text[2:]
    return text.lstrip("/")


def run_cmd(cmd: list[str], cwd: Path) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        cmd,
        cwd=str(cwd),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )


def git_run(root: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return run_cmd(["git", "-c", "core.quotepath=false", "-C", str(root), *args], cwd=root)


def collect_changed_files(root: Path, base: str) -> tuple[list[str], list[str]]:
    """返回 (committed_files, worktree_extra_files)。"""
    res = git_run(root, "diff", "--no-renames", "--name-only", "-z", f"{base}...HEAD")
    if res.returncode != 0:
        res = git_run(root, "diff", "--no-renames", "--name-only", "-z", f"{base}..HEAD")
    committed = [normalize(p) for p in res.stdout.split("\0") if p]

    wt_files: list[str] = []
    porcelain = git_run(root, "status", "--porcelain", "--untracked-files=all", "--no-renames", "-z")
    if porcelain.returncode == 0 and porcelain.stdout:
        for entry in porcelain.stdout.split("\0"):
            if entry:
                wt_files.append(normalize(entry[3:]))
    return sorted(set(committed)), sorted(set(wt_files))


def parse_added_lines_from_diff(diff_text: str) -> dict[str, list[tuple[int, str]]]:
    added: dict[str, list[tuple[int, str]]] = {}
    current_path: str | None = None
    new_lineno = 0
    for raw in diff_text.splitlines():
        if raw.startswith("+++ "):
            target = raw[4:]
            if target == "/dev/null":
                current_path = None
            elif target.startswith("b/"):
                current_path = normalize(target[2:])
            else:
                current_path = normalize(target)
            continue
        if raw.startswith("--- "):
            continue
        if raw.startswith("@@ "):
            m = HUNK_RE.match(raw)
            if m:
                new_lineno = int(m.group(1))
            continue
        if current_path is None:
            continue
        if raw.startswith("+"):
            added.setdefault(current_path, []).append((new_lineno, raw[1:]))
            new_lineno += 1
        elif raw.startswith(" "):
            new_lineno += 1
    return added


def strip_c_file_comments_and_strings(lines: list[str]) -> list[str]:
    """按文件逐行状态机剥离 C/C++ 单行注释、跨行 /* ... */ 块注释与字符串字面量。"""
    stripped: list[str] = []
    in_block = False
    for line in lines:
        out: list[str] = []
        i = 0
        n = len(line)
        in_str = ""
        while i < n:
            if in_block:
                end = line.find("*/", i)
                if end < 0:
                    break
                in_block = False
                i = end + 2
                continue
            ch = line[i]
            if in_str:
                if ch == "\\" and i + 1 < n:
                    i += 2
                    continue
                if ch == in_str:
                    in_str = ""
                i += 1
                continue
            if ch == "/" and i + 1 < n and line[i + 1] == "/":
                break
            if ch == "/" and i + 1 < n and line[i + 1] == "*":
                end = line.find("*/", i + 2)
                if end < 0:
                    in_block = True
                    break
                i = end + 2
                continue
            if ch in ('"', "'"):
                in_str = ch
                i += 1
                continue
            out.append(ch)
            i += 1
        stripped.append("".join(out))
    return stripped


def strip_c_comments_and_strings(line: str) -> str:
    """单行剥离辅助函数（复用跨行状态机实现）。"""
    return strip_c_file_comments_and_strings([line])[0]


def is_test_or_vendor_c_path(path: str) -> bool:
    norm = normalize(path)
    parts = norm.split("/")
    filename = parts[-1].lower()
    if any(p in ("tests", "test", "third_party", "vendor", "fixtures") for p in parts):
        return True
    if filename.endswith(("_test.c", "_test.h", "_tests.c", "_tests.h")):
        return True
    if filename.startswith("test_"):
        return True
    return False


def _extract_brace_body(text: str, open_brace_idx: int) -> str | None:
    depth = 0
    for idx in range(open_brace_idx, len(text)):
        ch = text[idx]
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return text[open_brace_idx + 1 : idx]
    return None


def parse_c_structs(text: str) -> dict[str, str]:
    """从 C/H 源码中提取 struct Tag { ... } 与 typedef struct [Tag] { ... } Alias; 的结构体内容。"""
    structs: dict[str, str] = {}
    # 1) typedef struct [Tag] { ... } Alias;
    for m in re.finditer(r"\btypedef\s+struct(?:\s+([A-Za-z_][A-Za-z0-9_]*))?\s*\{", text):
        tag = m.group(1)
        open_idx = m.end() - 1
        body = _extract_brace_body(text, open_idx)
        if body is None:
            continue
        after_start = open_idx + len(body) + 2
        tail = text[after_start : after_start + 160]
        alias_m = re.match(r"\s*([A-Za-z_][A-Za-z0-9_]*)\s*;", tail)
        if tag:
            structs[tag] = body
        if alias_m:
            structs[alias_m.group(1)] = body

    # 2) struct Tag { ... };
    for m in re.finditer(r"(?<!typedef\s)\bstruct\s+([A-Za-z_][A-Za-z0-9_]*)\s*\{", text):
        tag = m.group(1)
        open_idx = m.end() - 1
        body = _extract_brace_body(text, open_idx)
        if body is not None and tag not in structs:
            structs[tag] = body

    # 3) typedef struct Tag Alias;（前向 typedef）
    for m in re.finditer(r"\btypedef\s+struct\s+([A-Za-z_][A-Za-z0-9_]*)\s+([A-Za-z_][A-Za-z0-9_]*)\s*;", text):
        tag, alias = m.group(1), m.group(2)
        if tag in structs and alias not in structs:
            structs[alias] = structs[tag]
        elif alias in structs and tag not in structs:
            structs[tag] = structs[alias]
    return structs


def load_translation_unit_structs(root: Path, rel_path: str) -> dict[str, str]:
    """加载该 .c/.h 文件及其本地同模块头文件中的结构体定义。"""
    full = root / rel_path
    if not full.is_file():
        return {}
    texts: list[str] = []
    main_text = full.read_text(encoding="utf-8", errors="replace")
    texts.append(main_text)

    seen: set[Path] = {full.resolve()}
    parent = full.parent
    search_dirs = [parent]
    if parent.name == "src":
        inc_dir = parent.parent / "include"
        if inc_dir.is_dir():
            search_dirs.append(inc_dir)
    for inc in LOCAL_INCLUDE_RE.findall(main_text):
        for base_dir in search_dirs:
            cand = (base_dir / inc).resolve()
            if cand.is_file() and cand not in seen:
                seen.add(cand)
                texts.append(cand.read_text(encoding="utf-8", errors="replace"))
                break
    # 也顺带读同目录 *.h 覆盖间接包含的内部头
    for hdr in sorted(parent.glob("*.h")):
        resolved = hdr.resolve()
        if resolved not in seen:
            seen.add(resolved)
            texts.append(hdr.read_text(encoding="utf-8", errors="replace"))

    combined = "\n".join(texts)
    return parse_c_structs(combined)


def _extract_statement_around(stripped_lines: list[str], lineno: int) -> str:
    """从已剥离注释与字符串的源码行中提取包含第 lineno 行（1-indexed）的单条 C 语句，避免跨 `;` 混入相邻语句。"""
    idx = lineno - 1
    if idx < 0 or idx >= len(stripped_lines):
        return ""
    win_start = max(0, idx - 4)
    win_end = min(len(stripped_lines), idx + 5)
    parts: list[str] = []
    target_start = 0
    target_end = 0
    cursor = 0
    for i in range(win_start, win_end):
        seg = stripped_lines[i].strip()
        if i == idx:
            target_start = cursor
            target_end = cursor + len(seg)
        parts.append(seg)
        cursor += len(seg) + 1
    joined = " ".join(parts)
    # 定位目标行中 XIAOTAI_MEM_BULK 的偏移
    anchor = joined.find("XIAOTAI_MEM_BULK", target_start, target_end)
    if anchor < 0:
        anchor = target_start
    # 向左截断到最近的语句分隔符
    left = 0
    for sep in (";", "{", "}"):
        pos = joined.rfind(sep, 0, anchor)
        if pos >= 0:
            left = max(left, pos + 1)
    # 向右截断到最近的语句结束符
    right = len(joined)
    for sep in (";", "}"):
        pos = joined.find(sep, anchor)
        if pos >= 0:
            right = min(right, pos + 1)
    return joined[left:right].strip()


def _infer_bulk_alloc_types(stripped_lines: list[str], lineno: int, structs: dict[str, str]) -> set[str]:
    """针对第 lineno 行（1-indexed）的 XIAOTAI_MEM_BULK 分配语句，推断其目标结构体类型名。"""
    stmt = _extract_statement_around(stripped_lines, lineno)
    if not stmt or not BULK_ALLOC_RE.search(stmt):
        return set()

    found: set[str] = set()
    # 1) sizeof(Type) / sizeof(struct Tag)
    for m in SIZEOF_TYPE_RE.finditer(stmt):
        cand = m.group(1)
        if cand in structs:
            found.add(cand)

    # 2) LHS 类型：Type *var = xiaotai_mem_...
    lhs_m = re.search(
        r"\b(?:struct\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\*\s*[A-Za-z_][A-Za-z0-9_]*\s*=\s*(?:\([^)]*\)\s*)?xiaotai_mem_",
        stmt,
    )
    if lhs_m and lhs_m.group(1) in structs:
        found.add(lhs_m.group(1))

    # 3) sizeof(*var) 或 sizeof(*obj->field)：在附近 80 行内查找 var 的指针声明
    window_text = "\n".join(stripped_lines[max(0, lineno - 80) : lineno])
    for m in SIZEOF_DEREF_RE.finditer(stmt):
        expr = m.group(1)
        if "->" in expr:
            root_var, field = expr.rsplit("->", 1)
            root_var = root_var.split("->")[-1]
            # 先找 root_var 类型，再在结构体内查 field 类型
            var_m = list(
                re.finditer(
                    rf"\b(?:struct\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\*\s*{re.escape(root_var)}\b",
                    window_text,
                )
            )
            if var_m:
                parent_type = var_m[-1].group(1)
                body = structs.get(parent_type, "")
                field_m = re.search(
                    rf"\b(?:struct\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\*\s*{re.escape(field)}\b",
                    body,
                )
                if field_m and field_m.group(1) in structs:
                    found.add(field_m.group(1))
        else:
            var_m = list(
                re.finditer(
                    rf"\b(?:struct\s+)?([A-Za-z_][A-Za-z0-9_]*)\s*\*\s*{re.escape(expr)}\b",
                    window_text,
                )
            )
            if var_m and var_m[-1].group(1) in structs:
                found.add(var_m[-1].group(1))
    return found


def _find_sync_primitives_in_struct(
    type_name: str, structs: dict[str, str], depth: int = 0
) -> tuple[list[str], list[str]]:
    """返回 (kernel_sync_primitives, atomic_fields)，支持嵌套一层值成员检查。"""
    body = structs.get(type_name, "")
    if not body:
        return [], []
    cleaned_body = "\n".join(strip_c_file_comments_and_strings(body.splitlines()))
    syncs = sorted(set(KERNEL_SYNC_RE.findall(cleaned_body)))
    atomics = sorted(set(ATOMIC_FIELD_RE.findall(cleaned_body)))
    if depth < 1:
        for known in structs:
            if known == type_name:
                continue
            # 仅检查按值内嵌（非指针成员）的同模块结构体
            if re.search(rf"\b(?:struct\s+)?{re.escape(known)}\s+[A-Za-z_]", cleaned_body):
                sub_syncs, sub_atomics = _find_sync_primitives_in_struct(known, structs, depth + 1)
                syncs = sorted(set(syncs + sub_syncs))
                atomics = sorted(set(atomics + sub_atomics))
    return syncs, atomics


# ---------------------------------------------------------------------------
# 七大核心检查项
# ---------------------------------------------------------------------------

def check_baseline_and_conflict(root: Path, base: str, wt_files: list[str]) -> CheckResult:
    behind_res = git_run(root, "rev-list", "--count", f"HEAD..{base}")
    ahead_res = git_run(root, "rev-list", "--count", f"{base}..HEAD")
    behind = int(behind_res.stdout.strip() or "0") if behind_res.returncode == 0 else 0
    ahead = int(ahead_res.stdout.strip() or "0") if ahead_res.returncode == 0 else 0

    details: list[str] = [f"相对 {base}：领先 {ahead} 笔提交，落后 {behind} 笔提交"]
    if wt_files:
        details.append(f"当前工作区存在 {len(wt_files)} 个未提交/未跟踪改动文件（请记得提交后再推送）")

    mt = git_run(root, "merge-tree", "--write-tree", base, "HEAD")
    if mt.returncode == 1:
        conflicts = [
            line.strip()
            for line in (mt.stdout + "\n" + mt.stderr).splitlines()
            if "CONFLICT" in line or line.startswith("CONFLICT")
        ]
        if not conflicts:
            conflicts = [l.strip() for l in (mt.stdout + "\n" + mt.stderr).splitlines()[1:10] if l.strip()]
        details.append("git merge-tree --write-tree 检测到真实合并冲突：")
        details.extend(f"  {c}" for c in conflicts[:10])
        return CheckResult(
            id="baseline_conflict",
            name="1. 基线同步与合并冲突预检",
            status=STATUS_FAIL,
            summary=f"与 {base} 存在合并冲突（落后 {behind} 笔提交）",
            details=details,
            fix=f"git fetch origin && git rebase {base}",
        )
    if mt.returncode not in (0, 1):
        err_note = (mt.stderr or mt.stdout).strip().splitlines()[:1]
        reason = f"（{err_note[0]}）" if err_note else f"（退出码 {mt.returncode}）"
        details.append(f"提示：未能执行 merge-tree --write-tree 试合并{reason}，已跳过自动冲突试合并")

    if behind > 0:
        return CheckResult(
            id="baseline_conflict",
            name="1. 基线同步与合并冲突预检",
            status=STATUS_WARN,
            summary=f"落后 {base} 共 {behind} 笔提交（无直接合并冲突）",
            details=details,
            fix=f"git fetch origin && git rebase {base}",
        )

    return CheckResult(
        id="baseline_conflict",
        name="1. 基线同步与合并冲突预检",
        status=STATUS_PASS,
        summary=f"已对齐最新 {base}，无合并冲突（领先 {ahead} 笔提交）",
        details=details,
    )


def check_commit_hygiene(root: Path, base: str) -> CheckResult:
    script = root / "tools/check_commit_hygiene.py"
    if not script.is_file():
        return CheckResult("commit_hygiene", "2a. 逐提交历史卫生检查", STATUS_SKIP, "未找到 tools/check_commit_hygiene.py")
    res = run_cmd([sys.executable, str(script), "--root", str(root), "--base", base], cwd=root)
    if res.returncode != 0:
        out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
        return CheckResult(
            id="commit_hygiene",
            name="2a. 逐提交历史卫生检查",
            status=STATUS_FAIL,
            summary="发现密钥、未登记二进制或超限历史大文件",
            details=out[:20],
            fix=f"使用 git rebase -i {base} 彻底从提交历史中移除大文件/二进制或密钥后重跑（切勿仅在新提交删除）",
        )
    return CheckResult(
        id="commit_hygiene",
        name="2a. 逐提交历史卫生检查",
        status=STATUS_PASS,
        summary=f"工作树及 {base}..HEAD 逐提交对象卫生检查通过",
    )


def check_dco(root: Path, base: str) -> CheckResult:
    script = root / "tools/check_dco.py"
    if not script.is_file():
        return CheckResult("dco", "2b. DCO 签署检查", STATUS_SKIP, "未找到 tools/check_dco.py")
    res = run_cmd([sys.executable, str(script), "--repo", str(root), "--base", base, "--head", "HEAD"], cwd=root)
    if res.returncode != 0:
        out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
        return CheckResult(
            id="dco",
            name="2b. DCO 签署检查",
            status=STATUS_FAIL,
            summary="存在缺少或作者不匹配的 Signed-off-by 提交",
            details=out[:15],
            fix=f"git rebase --signoff {base}  # 单笔提交可执行 git commit --amend -s",
        )
    return CheckResult(
        id="dco",
        name="2b. DCO 签署检查",
        status=STATUS_PASS,
        summary=f"{base}..HEAD 全部提交 DCO 签署合规",
    )


def check_diff_whitespace(root: Path, base: str, wt_files: list[str]) -> CheckResult:
    issues: list[str] = []
    seen: set[str] = set()
    commands = [
        ("diff", "--check", f"{base}...HEAD"),
        ("diff", "--cached", "--check"),
        ("diff", "--check"),
    ]
    for cmd_args in commands:
        res = git_run(root, *cmd_args)
        if res.returncode != 0 and res.stdout.strip():
            for line in res.stdout.strip().splitlines():
                if line not in seen:
                    seen.add(line)
                    issues.append(line)
                    if len(issues) >= 20:
                        break
        if len(issues) >= 20:
            break
    if issues:
        return CheckResult(
            id="diff_whitespace",
            name="2c. 空白字符与冲突标记检查",
            status=STATUS_FAIL,
            summary=f"git diff --check 发现 {len(issues)} 处空白/冲突标记问题",
            details=issues,
            fix="清理提示处的行尾空白或冲突标记后重新提交",
        )
    return CheckResult(
        id="diff_whitespace",
        name="2c. 空白字符与冲突标记检查",
        status=STATUS_PASS,
        summary="无行尾空白或遗留冲突标记",
    )


def check_commit_refs(root: Path, base: str) -> CheckResult:
    revs = git_run(root, "rev-list", "--no-merges", "--reverse", f"{base}..HEAD")
    commits = [c for c in revs.stdout.splitlines() if c.strip()]
    if not commits:
        return CheckResult(
            id="commit_refs",
            name="2d. 提交 Refs / 关闭关键词规范",
            status=STATUS_PASS,
            summary=f"相对 {base} 暂无新提交",
        )
    warnings: list[str] = []
    for sha in commits:
        meta = git_run(root, "show", "-s", "--format=%s%n%B", sha).stdout
        lines = meta.splitlines()
        subject = lines[0] if lines else ""
        body = "\n".join(lines[1:])
        short = sha[:10]
        closing = CLOSING_ISSUE_RE.findall(body)
        if closing:
            warnings.append(
                f"{short} ({subject}) 含自动关闭关键词 {', '.join(closing)}："
                "多 PR 跟踪主单请改用 Refs #<n>，避免合入时误关主 Issue"
            )
        elif not REFS_ISSUE_RE.search(body):
            warnings.append(f"{short} ({subject}) 未包含 Refs #<n> 关联 Issue")
    if warnings:
        return CheckResult(
            id="commit_refs",
            name="2d. 提交 Refs / 关闭关键词规范",
            status=STATUS_WARN,
            summary=f"{len(warnings)} 条提交建议核对 Refs #<n> 或关闭关键词",
            details=warnings,
            fix=f"git commit --amend  # 或 git rebase -i {base} 在正文补充 Refs #<Issue编号>",
        )
    return CheckResult(
        id="commit_refs",
        name="2d. 提交 Refs / 关闭关键词规范",
        status=STATUS_PASS,
        summary=f"全部 {len(commits)} 笔提交已关联 Issue 且无误关关键词",
    )


def check_header_registration(root: Path, base: str, changed: list[str]) -> CheckResult:
    from check_3_0_static_gates import classify_repo_path, is_module_test_file

    errors = []
    added = {}
    for path in changed:
        if not path.endswith(".h") or "/include/xiaotai/" not in path or not (root / path).is_file():
            continue
        module = classify_repo_path(path)
        if module in (None, "products", "port", "media_plugin") or is_module_test_file(path):
            continue
        if git_run(root, "cat-file", "-e", f"{base}:{path}").returncode:
            added[path] = module
    if added:
        try:
            table = json.loads((root / "tools/3_0_header_layers.json").read_text(encoding="utf-8"))["headers"]
            if not isinstance(table, dict):
                raise ValueError("headers 必须是对象")
        except (OSError, ValueError, KeyError, TypeError) as exc:
            errors.append(str(exc))
            table = {}
        for path, module in added.items():
            key = path.rsplit("/include/", 1)[1]
            if table.get(key) != module:
                errors.append(f"{path} 应登记为 {module}，当前为 {table.get(key, '未登记')}")
    return CheckResult("header_registration", "新增公开头登记", STATUS_FAIL if errors else STATUS_PASS,
                       "请同步 tools/3_0_header_layers.json" if errors else f"已核对 {len(added)} 个新增公开头", errors)


def check_protected_paths(
    root: Path, base: str, all_changed: list[str], wt_files: list[str]
) -> tuple[CheckResult, list[str]]:
    protected_set: set[str] = set()
    script = root / "tools/check_protected_paths.py"
    if script.is_file():
        res = run_cmd([sys.executable, str(script), "--root", str(root), "--base", base], cwd=root)
        if res.returncode == 0:
            lines = [l.strip() for l in res.stdout.splitlines() if l.strip()]
            if lines and lines[0].startswith("受保护路径改动"):
                protected_set.update(normalize(p) for p in lines[1:] if p)
        else:
            protected_set.update(gates.protected_changes(all_changed))
    else:
        protected_set.update(gates.protected_changes(all_changed))
    if wt_files:
        protected_set.update(gates.protected_changes(wt_files))
    protected = sorted(protected_set)
    if not protected:
        return (
            CheckResult(
                id="protected_paths",
                name="3. 受保护路径与混改预警",
                status=STATUS_PASS,
                summary="未触及受保护路径，无需 interface-change 标签",
            ),
            [],
        )

    impl_files = [
        p
        for p in all_changed
        if not gates.is_protected_path(p)
        and p.startswith(IMPL_PREFIXES)
        and not gates.is_contract_test(p)
        and not is_test_or_vendor_c_path(p)
        and not p.lower().endswith(".md")
    ]
    strict_protected = [
        p
        for p in protected
        if p == "AGENTS.md"
        or p.endswith("/AGENTS.md")
        or p.startswith(STRICT_SPLIT_PROTECTED_PREFIXES)
    ]

    details = [f"命中受保护路径（{len(protected)} 个）："] + [f"  {p}" for p in protected[:20]]
    if len(protected) > 20:
        details.append(f"  ...（共 {len(protected)} 个）")

    conflicts = gates.public_header_conflicts(all_changed, root=root, base=base, worktree=True)
    if conflicts:
        details.extend(f"  混提：{p}" for p in conflicts)
        return CheckResult(
            "protected_paths", "3. 受保护路径与混改预警", STATUS_FAIL,
            "公开头须独立提交并挂 interface-change 标签", details,
            "仅保留公开头、契约测试、文档及对应边界台账",
        ), protected

    mixed = len(impl_files) >= 3 or (bool(impl_files) and bool(strict_protected))
    if mixed:
        details.append(f"同时改动了 {len(impl_files)} 个非受保护实现文件（存在混改风险）：")
        details.extend(f"  {p}" for p in impl_files[:10])
        return (
            CheckResult(
                id="protected_paths",
                name="3. 受保护路径与混改预警",
                status=STATUS_WARN,
                summary=(
                    f"命中受保护路径（{len(protected)} 个）且混改 {len(impl_files)} 个实现文件，"
                    "必须挂 interface-change 标签并优先拆分为独立接口/规则 PR"
                ),
                details=details,
                fix="按协作规则拆出独立的接口/规则 PR（挂 interface-change 标签，由代码所有者审批），合入后再提实现 PR",
            ),
            protected,
        )

    return (
        CheckResult(
            id="protected_paths",
            name="3. 受保护路径与混改预警",
            status=STATUS_WARN,
            summary=f"命中 {len(protected)} 个受保护路径，PR 必须挂 interface-change 标签并由代码所有者审批",
            details=details,
            fix="创建 PR 时添加 --label interface-change，确保仅包含单一接口/规则主题",
        ),
        protected,
    )


def check_docs_redlines_gate(root: Path, base: str) -> CheckResult:
    script = root / "tools/check_docs_redlines.py"
    if not script.is_file():
        return CheckResult("docs_redlines", "4. 公开文档红线静态扫描", STATUS_SKIP, "未找到 tools/check_docs_redlines.py")
    res = run_cmd([sys.executable, str(script), "--root", str(root), "--base", base, "--json"], cwd=root)
    if res.returncode == 0:
        return CheckResult(
            id="docs_redlines",
            name="4. 公开文档红线静态扫描",
            status=STATUS_PASS,
            summary="新增公开文档行未发现内部跟踪/排期等待/本机路径或断链",
        )
    details: list[str] = []
    try:
        payload = json.loads(res.stdout)
        if payload.get("error"):
            details.append(str(payload["error"]))
        for item in payload.get("findings", [])[:20]:
            where = f"{item['path']}:{item['line']}" if item.get("line") else item["path"]
            details.append(f"[{item['rule']}] {where}: {item['message']}")
    except ValueError:
        details = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()][:20]
    return CheckResult(
        id="docs_redlines",
        name="4. 公开文档红线静态扫描",
        status=STATUS_FAIL,
        summary=f"发现 {len(details)} 处公开文档红线违规",
        details=details,
        fix="公开文档只写“能做什么 / 怎么用 / 怎么开发”，删除内部跟踪清单、排期/协作等待措辞与本机路径，并修复相对链接",
    )


def check_c_memory_guardrails(root: Path, base: str, wt_files: list[str]) -> CheckResult:
    mb = git_run(root, "merge-base", base, "HEAD")
    diff_base = mb.stdout.strip() if mb.returncode == 0 and mb.stdout.strip() else base
    diff_res = git_run(root, "diff", "-U0", "--no-renames", diff_base, "--", "*.c", "*.h")
    added_by_file = parse_added_lines_from_diff(diff_res.stdout) if diff_res.returncode == 0 else {}

    # 补充工作树中未跟踪的 .c/.h
    for rel_path in wt_files:
        if not rel_path.endswith((".c", ".h")) or rel_path in added_by_file:
            continue
        full = root / rel_path
        if full.is_file():
            text = full.read_text(encoding="utf-8", errors="replace")
            added_by_file[rel_path] = [(i, l) for i, l in enumerate(text.splitlines(), 1)]

    if not added_by_file:
        return CheckResult(
            id="c_memory_guardrails",
            name="5. 跨平台内存与 C 静态护栏",
            status=STATUS_PASS,
            summary="本次未改动 .c/.h 文件",
        )

    errors: list[str] = []
    warnings: list[str] = []

    for rel_path in sorted(added_by_file):
        full = root / rel_path
        if not full.is_file():
            continue
        file_lines = full.read_text(encoding="utf-8", errors="replace").splitlines()
        stripped_lines = strip_c_file_comments_and_strings(file_lines)
        is_test_or_vendor = is_test_or_vendor_c_path(rel_path)
        is_portable_prod = rel_path.startswith(PORTABLE_C_PREFIXES) and not is_test_or_vendor
        structs: dict[str, str] | None = None

        for lineno, raw_line in added_by_file[rel_path]:
            code = stripped_lines[lineno - 1] if 1 <= lineno <= len(stripped_lines) else strip_c_comments_and_strings(raw_line)
            if not code.strip():
                continue

            # 5a: 3.0 可移植生产层禁止直接裸用 malloc/calloc/realloc/free
            if is_portable_prod and RAW_HEAP_RE.search(code):
                warnings.append(
                    f"[RAW_HEAP] {rel_path}:{lineno}: 生产代码出现裸堆调用 -> {raw_line.strip()[:100]}"
                )

            # 5b: XIAOTAI_MEM_BULK 分配内嵌内核同步对象检测（ESP-IDF StaticSemaphore_t 内部 RAM 契约）
            if not is_test_or_vendor and "XIAOTAI_MEM_BULK" in code:
                stmt_text = _extract_statement_around(stripped_lines, lineno)
                if BULK_ALLOC_RE.search(stmt_text):
                    if structs is None:
                        structs = load_translation_unit_structs(root, rel_path)
                    target_types = _infer_bulk_alloc_types(stripped_lines, lineno, structs)
                    for type_name in sorted(target_types):
                        syncs, atomics = _find_sync_primitives_in_struct(type_name, structs)
                        if syncs:
                            errors.append(
                                f"[BULK_KERNEL_OBJ] {rel_path}:{lineno}: 结构体 {type_name} 内嵌内核同步对象 "
                                f"({', '.join(syncs)})，严禁分配至 XIAOTAI_MEM_BULK（违反 ESP-IDF StaticSemaphore_t 内部 RAM 契约）"
                            )
                        if atomics:
                            warnings.append(
                                f"[BULK_ATOMIC] {rel_path}:{lineno}: 结构体 {type_name} 含原子字段 "
                                f"({', '.join(atomics)})，放进 XIAOTAI_MEM_BULK 在 ARMv8-M PSRAM 上可能触发独占访存异常"
                            )

            # 5c: 无条件放大任务栈预算（>= 12288）未按 xiaotai_mem_has_external() 分档提示
            if not is_test_or_vendor:
                stack_m = STACK_BYTES_NUM_RE.search(code)
                if stack_m and int(stack_m.group(1)) >= 12288:
                    nearby = "\n".join(stripped_lines[max(0, lineno - 5) : min(len(stripped_lines), lineno + 5)])
                    if "xiaotai_mem_has_external" not in nearby:
                        warnings.append(
                            f"[UNCONDITIONED_STACK] {rel_path}:{lineno}: 任务栈固定设为 {stack_m.group(1)} B，"
                            "请核对无 PSRAM 板卡（如 ESP32-C3）是否应按 xiaotai_mem_has_external() 分档；"
                            "涉及 Flash/NVS 操作的任务须保持内部 RAM 栈"
                        )

    if errors:
        return CheckResult(
            id="c_memory_guardrails",
            name="5. 跨平台内存与 C 静态护栏",
            status=STATUS_FAIL,
            summary=f"发现 {len(errors)} 处 PSRAM 内嵌内核同步对象违规（另有 {len(warnings)} 条提示）",
            details=errors + warnings,
            fix=(
                "将含 xiaotai_mutex_t/xiaotai_signal_t/xiaotai_queue_t/xiaotai_events_t 的控制头留在 XIAOTAI_MEM_INTERNAL，"
                "大块纯数据负载单独拆出到 XIAOTAI_MEM_BULK；可移植生产层改用 xiaotai_mem_* 接口"
            ),
        )
    if warnings:
        return CheckResult(
            id="c_memory_guardrails",
            name="5. 跨平台内存与 C 静态护栏",
            status=STATUS_WARN,
            summary=f"发现 {len(warnings)} 条跨平台内存/栈预算注意事项",
            details=warnings,
            fix="生产代码改用 xiaotai_mem_alloc/calloc/free；大栈按 xiaotai_mem_has_external() 分档，ARMv8-M 避免在 PSRAM 上做独占原子操作",
        )
    return CheckResult(
        id="c_memory_guardrails",
        name="5. 跨平台内存与 C 静态护栏",
        status=STATUS_PASS,
        summary=f"已扫描 {len(added_by_file)} 个改动 C/H 文件，未发现裸堆或 PSRAM 内核对象违规",
    )


def _is_test_source_file(path: str) -> bool:
    name = normalize(path).rsplit("/", 1)[-1].lower()
    if name.startswith("test_") and name.endswith((".py", ".c", ".cpp", ".cc")):
        return True
    return name.endswith(
        ("_test.py", "_tests.py", "_test.c", "_tests.c", "_test.cpp", "_tests.cpp", "_test.cc")
    )


def _match_test_def_name(line: str) -> str | None:
    for rx in TEST_DEF_PATTERNS:
        m = rx.match(line)
        if m:
            return m.group(1).strip()
    return None


def _count_test_asserts(path: str, line: str) -> int:
    if path.endswith(".py"):
        code = line.split("#", 1)[0]
        return len(TEST_ASSERT_PY_RE.findall(code))
    code = strip_c_comments_and_strings(line)
    return len(TEST_ASSERT_C_RE.findall(code))


def check_test_shrinkage(root: Path, base: str) -> CheckResult:
    """检测测试文件整文件删除、测试函数/用例净减少或断言净减少（防止清理时误删仍在仓组件测试）。"""
    mb = git_run(root, "merge-base", base, "HEAD")
    diff_base = mb.stdout.strip() if mb.returncode == 0 and mb.stdout.strip() else base
    diff_res = git_run(root, "diff", "-M", "-U0", diff_base)
    if diff_res.returncode != 0:
        return CheckResult("test_shrinkage", "5b. 测试用例缩水检测", STATUS_SKIP, "无法获取差异，已跳过测试缩水检测")

    file_stats: dict[str, dict[str, object]] = {}
    cur_old: str | None = None
    cur_new: str | None = None
    active_path: str | None = None

    for raw in diff_res.stdout.splitlines():
        if raw.startswith("--- "):
            src = raw[4:]
            cur_old = None if src == "/dev/null" else normalize(src[2:] if src.startswith("a/") else src)
            active_path = None
            continue
        if raw.startswith("+++ "):
            dst = raw[4:]
            cur_new = None if dst == "/dev/null" else normalize(dst[2:] if dst.startswith("b/") else dst)
            if cur_new is None and cur_old and _is_test_source_file(cur_old):
                st = file_stats.setdefault(
                    cur_old, {"deleted": False, "rem_defs": [], "add_defs": [], "rem_asserts": 0, "add_asserts": 0}
                )
                st["deleted"] = True
                active_path = cur_old
            elif cur_new and _is_test_source_file(cur_new):
                file_stats.setdefault(
                    cur_new, {"deleted": False, "rem_defs": [], "add_defs": [], "rem_asserts": 0, "add_asserts": 0}
                )
                active_path = cur_new
            else:
                active_path = None
            continue
        if active_path is None:
            continue
        if raw.startswith("-") and not raw.startswith("---"):
            line = raw[1:]
            st = file_stats[active_path]
            name = _match_test_def_name(line)
            if name:
                st["rem_defs"].append(name)
            st["rem_asserts"] += _count_test_asserts(active_path, line)
        elif raw.startswith("+") and not raw.startswith("+++"):
            line = raw[1:]
            st = file_stats[active_path]
            name = _match_test_def_name(line)
            if name:
                st["add_defs"].append(name)
            st["add_asserts"] += _count_test_asserts(active_path, line)

    if not file_stats:
        return CheckResult(
            id="test_shrinkage",
            name="5b. 测试用例缩水检测",
            status=STATUS_PASS,
            summary="本次未修改既有测试文件",
        )

    warnings: list[str] = []
    for rel_path in sorted(file_stats):
        st = file_stats[rel_path]
        rem_defs: list[str] = st["rem_defs"]
        add_defs: list[str] = st["add_defs"]
        rem_asserts: int = st["rem_asserts"]
        add_asserts: int = st["add_asserts"]
        if st["deleted"]:
            warnings.append(
                f"[TEST_DELETED] {rel_path}: 整文件删除测试文件（移除 {len(rem_defs)} 个用例 / {rem_asserts} 处断言），"
                "请确认被测组件已移除，严禁误删仍在仓组件的回归测试"
            )
            continue
        if len(rem_defs) > len(add_defs):
            removed_only = [n for n in rem_defs if n not in add_defs][:6]
            names_hint = f"（如 {', '.join(removed_only)}）" if removed_only else ""
            warnings.append(
                f"[TEST_SHRINK] {rel_path}: 测试用例净减少（-{len(rem_defs)} / +{len(add_defs)}）{names_hint}"
            )
        elif rem_asserts > add_asserts and len(add_defs) == 0:
            warnings.append(
                f"[ASSERT_SHRINK] {rel_path}: 测试断言净减少（-{rem_asserts} / +{add_asserts}），请确认未削弱既有回归约束"
            )

    if warnings:
        return CheckResult(
            id="test_shrinkage",
            name="5b. 测试用例缩水检测",
            status=STATUS_WARN,
            summary=f"检测到 {len(warnings)} 处测试文件/用例或断言净减少，请核对是否误删",
            details=warnings,
            fix="核对被删用例与断言是否属于仍在仓组件；若属误删请恢复并补齐回归测试",
        )
    return CheckResult(
        id="test_shrinkage",
        name="5b. 测试用例缩水检测",
        status=STATUS_PASS,
        summary=f"已核对 {len(file_stats)} 个改动测试文件，无测试用例或断言缩水",
    )


def _regex_ends_with_unescaped_dollar(pattern: str) -> bool:
    if not pattern.endswith("$"):
        return False
    backslashes = 0
    idx = len(pattern) - 2
    while idx >= 0 and pattern[idx] == "\\":
        backslashes += 1
        idx -= 1
    return (backslashes % 2) == 0


def check_schema_newline_trap(root: Path, base: str, wt_files: list[str]) -> CheckResult:
    """拦截 boards/schema/*.json 新增/修改的 pattern 使用末尾 `$`（Python jsonschema 会放行尾随换行）。"""
    mb = git_run(root, "merge-base", base, "HEAD")
    diff_base = mb.stdout.strip() if mb.returncode == 0 and mb.stdout.strip() else base
    diff_res = git_run(root, "diff", "-M", "-U0", diff_base, "--", "boards/schema/*.json")
    added_by_file = parse_added_lines_from_diff(diff_res.stdout) if diff_res.returncode == 0 else {}

    for rel_path in wt_files:
        norm = normalize(rel_path)
        if not (norm.startswith("boards/schema/") and norm.endswith(".json")) or norm in added_by_file:
            continue
        full = root / norm
        if full.is_file():
            text = full.read_text(encoding="utf-8", errors="replace")
            added_by_file[norm] = [(i, l) for i, l in enumerate(text.splitlines(), 1)]

    if not added_by_file:
        return CheckResult(
            id="schema_newline_trap",
            name="5c. JSON Schema 尾随换行陷阱检测",
            status=STATUS_PASS,
            summary="本次未改动 boards/schema/*.json",
        )

    errors: list[str] = []
    for rel_path in sorted(added_by_file):
        for lineno, line in added_by_file[rel_path]:
            for m in SCHEMA_PATTERN_RE.finditer(line):
                raw_json_str = m.group(1)
                try:
                    decoded = json.loads(f'"{raw_json_str}"')
                except ValueError:
                    decoded = raw_json_str
                if isinstance(decoded, str) and _regex_ends_with_unescaped_dollar(decoded):
                    errors.append(
                        f"[SCHEMA_DOLLAR_EOF] {rel_path}:{lineno}: pattern=\"{decoded}\" 以 `$` 结尾，"
                        "Python jsonschema 会放行末尾换行符，导致与 re.fullmatch 漂移"
                    )

    if errors:
        return CheckResult(
            id="schema_newline_trap",
            name="5c. JSON Schema 尾随换行陷阱检测",
            status=STATUS_FAIL,
            summary=f"发现 {len(errors)} 处 JSON Schema pattern 使用末尾 `$` 陷阱",
            details=errors,
            fix='将 pattern 末尾的 `$` 改为 `(?![\\s\\S])` 或 `\\Z`（禁止放行末尾换行符）',
        )
    return CheckResult(
        id="schema_newline_trap",
        name="5c. JSON Schema 尾随换行陷阱检测",
        status=STATUS_PASS,
        summary=f"已检查 {len(added_by_file)} 份 Schema 变更，无末尾 `$` 尾随换行陷阱",
    )


def _base_board_id(root: Path, base: str, rel_path: str) -> str | None:
    res = git_run(root, "show", f"{base}:{rel_path}")
    if res.returncode != 0:
        return None
    try:
        data = json.loads(res.stdout)
        return data.get("id") if isinstance(data, dict) else None
    except ValueError:
        return None


def check_board_naming_and_matrix(
    root: Path, base: str, all_changed: list[str], *, full: bool, quick: bool
) -> list[CheckResult]:
    results: list[CheckResult] = []
    board_jsons = [p for p in all_changed if p.startswith("boards/") and p.endswith("/board.json")]
    tooling_hit = any(p.startswith(BOARD_TOOLING_TRIGGERS) for p in all_changed)

    # 6a: 新增或改名的 board.json ID 命名规范检查
    naming_warnings: list[str] = []
    for rel_path in board_jsons:
        full_path = root / rel_path
        if not full_path.is_file():
            continue
        try:
            data = json.loads(full_path.read_text(encoding="utf-8"))
        except ValueError:
            continue
        board_id = data.get("id", "")
        if not isinstance(board_id, str) or not board_id:
            continue
        old_id = _base_board_id(root, base, rel_path)
        if old_id == board_id:
            continue  # 存量未改 ID 不重复告警
        m = UNHYPHENATED_ESP_CHIP_RE.search(board_id)
        if m:
            chip = m.group(1)
            hyphenated = chip[:5] + "-" + chip[5:]
            naming_warnings.append(
                f"{rel_path}: id='{board_id}' 中芯片名 '{chip}' 未按官方型号加连字符（建议核对是否应为 '{hyphenated}'）"
            )
        if board_id != board_id.lower() or "_" in board_id:
            naming_warnings.append(
                f"{rel_path}: id='{board_id}' 应使用全小写与连字符（禁止大写或下划线）"
            )
        if board_id.endswith("-v3"):
            naming_warnings.append(
                f"{rel_path}: id='{board_id}' 含 '-v3' 后缀，请确认是否为官方硬件版次（禁止自造 3.0 后缀；仅当引脚不兼容改版时经维护者确认保留版次）"
            )

    if naming_warnings:
        results.append(
            CheckResult(
                id="board_naming",
                name="6a. 板卡命名规范提醒",
                status=STATUS_WARN,
                summary=f"检测到 {len(naming_warnings)} 处新增/改名板卡 ID 命名需核对",
                details=naming_warnings,
                fix="对照厂商官方型号全小写连字符转写（如 esp32-c6-touch-amoled-1-8），仅引脚不兼容改版经维护者确认保留版次后缀",
            )
        )
    elif board_jsons:
        results.append(
            CheckResult(
                id="board_naming",
                name="6a. 板卡命名规范提醒",
                status=STATUS_PASS,
                summary=f"已核对 {len(board_jsons)} 份变动 board.json 的 ID 命名",
            )
        )

    # 6b: 清单与生成配置校验（board/product 改动必跑，非 --quick 模式也默认执行）
    should_validate = tooling_hit or not quick
    if should_validate:
        build_py = root / "tools/build.py"
        if build_py.is_file():
            res = run_cmd([sys.executable, str(build_py), "--validate"], cwd=root)
            if res.returncode != 0:
                out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
                results.append(
                    CheckResult(
                        id="build_validate",
                        name="6b. 板卡与构建清单校验",
                        status=STATUS_FAIL,
                        summary="tools/build.py --validate 失败",
                        details=out[:20],
                        fix="python3 tools/build.py --validate  # 按报错修正 board.json 与 Schema 约束",
                    )
                )
            else:
                results.append(
                    CheckResult(
                        id="build_validate",
                        name="6b. 板卡与构建清单校验",
                        status=STATUS_PASS,
                        summary="tools/build.py --validate 通过",
                    )
                )

        gen_py = root / "tools/generate_3_0_config.py"
        if gen_py.is_file():
            res = run_cmd([sys.executable, str(gen_py), "--all", "--check"], cwd=root)
            if res.returncode != 0:
                out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
                results.append(
                    CheckResult(
                        id="generate_3_0_config",
                        name="6c. 3.0 清单驱动配置一致性",
                        status=STATUS_FAIL,
                        summary="generate_3_0_config.py --all --check 不一致",
                        details=out[:20],
                        fix="python3 tools/generate_3_0_config.py --all  # 重新生成并提交更新后的配置",
                    )
                )
            else:
                results.append(
                    CheckResult(
                        id="generate_3_0_config",
                        name="6c. 3.0 清单驱动配置一致性",
                        status=STATUS_PASS,
                        summary="generate_3_0_config.py --all --check 通过",
                    )
                )

    # 6d: 裁剪矩阵与可选引脚用例联动
    if tooling_hit:
        if full:
            failed_scripts: list[str] = []
            ran = 0
            for rel_test in MATRIX_TEST_SCRIPTS:
                test_path = root / rel_test
                if not test_path.is_file():
                    continue
                ran += 1
                res = run_cmd([sys.executable, str(test_path)], cwd=root)
                if res.returncode != 0:
                    tail = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()][-6:]
                    failed_scripts.append(f"{rel_test} 失败：" + " | ".join(tail))
            if failed_scripts:
                results.append(
                    CheckResult(
                        id="board_matrix_tests",
                        name="6d. 板卡 Schema 与裁剪矩阵单测",
                        status=STATUS_FAIL,
                        summary=f"{len(failed_scripts)}/{ran} 项板卡/产品矩阵测试失败",
                        details=failed_scripts,
                        fix="逐项运行失败的测试脚本，确认 companion / doorbell / headless-key 裁剪与可选引脚缺省均通过",
                    )
                )
            elif ran > 0:
                results.append(
                    CheckResult(
                        id="board_matrix_tests",
                        name="6d. 板卡 Schema 与裁剪矩阵单测",
                        status=STATUS_PASS,
                        summary=f"全部 {ran} 项板卡 Schema 与产品裁剪矩阵测试通过",
                    )
                )
        else:
            results.append(
                CheckResult(
                    id="board_matrix_hint",
                    name="6d. 多产品裁剪矩阵与可选引脚提醒",
                    status=STATUS_WARN,
                    summary="改动命中板卡/配置生成逻辑，提交前请执行 --full 覆盖多产品裁剪与可选引脚缺省用例",
                    details=[
                        "请核对 companion / doorbell / headless-key 产品裁剪矩阵及可选引脚（如无功放/无触摸/无扩展器）缺省场景",
                    ],
                    fix=f"python3 tools/check_pr_ready.py --base {base} --full",
                )
            )
    return results


def _missing_tool_reason(name: str) -> str:
    if name == "check_port_contract":
        gcc = os.getenv("XIAOTAI_ARM_GCC")
        configured = gcc and Path(gcc).is_file() and os.access(gcc, os.X_OK)
        if not configured and not shutil.which("arm-none-eabi-gcc"):
            return "缺少 arm-none-eabi-gcc"
    if name == "run_3_0_host_tests":
        for tool in (["wsl"] if os.name == "nt" else ["cmake", "ctest", "cc"]):
            if not shutil.which(tool):
                return f"缺少 {tool}"
    if name == "check_sh":
        if not shutil.which("bash"):
            return "缺少 bash"
        if not shutil.which("cc") or not shutil.which("gcov"):
            return "缺少 cc 或 gcov"
        with tempfile.TemporaryDirectory() as tmp:
            probe = subprocess.run(
                ["cc", "-I/usr/include/cjson", "-x", "c", "-", "-lcjson", "-o", str(Path(tmp) / "probe")],
                input=b"#include <cJSON.h>\nint main(void){return !cJSON_Version();}\n",
                capture_output=True,
                check=False,
            )
        if probe.returncode != 0:
            return "本机无法编译链接 cJSON（建议在 Linux Docker 容器内运行）"
        gcov_help = subprocess.run(["gcov", "--help"], capture_output=True, check=False).stdout
        if b"--json-format" not in gcov_help:
            return "本机 gcov 不支持 --json-format（建议在 Linux Docker 容器内运行）"
    return ""


def check_thread_inventory(root: Path) -> CheckResult:
    script = "tools/diagnostics/thread_inventory.py"
    result = run_cmd([sys.executable, "-B", script, "--root", str(root)], cwd=root)
    lines = (result.stdout + result.stderr).splitlines()
    if result.returncode:
        return CheckResult("thread_inventory", "线程清单", STATUS_FAIL, "线程清单检查失败",
                           lines[:20], f"核对 common/threads.json 后重跑 python3 {script}")
    if result.stderr.strip():
        return CheckResult("thread_inventory", "线程清单", STATUS_WARN, "线程清单检查有提醒", lines[:20])
    return CheckResult("thread_inventory", "线程清单", STATUS_PASS, result.stdout.strip())


def check_arch_metrics(root: Path, base: str) -> CheckResult:
    script = root / "tools/arch_metrics.py"
    if not script.is_file():
        script = ROOT / "tools/arch_metrics.py"
    result = run_cmd([sys.executable, str(script), "--diff", base], cwd=root)
    lines = (result.stdout + result.stderr).splitlines()
    if result.returncode:
        status, summary = STATUS_FAIL, "架构指标退步或检查执行失败"
    elif any(line.startswith("WARNING ") for line in lines):
        status, summary = STATUS_WARN, "架构指标有提醒，请在评审时核对"
    else:
        status, summary = STATUS_PASS, "架构指标无退步"
    fix = f"核对阈值和退步项后重跑 python3 tools/arch_metrics.py --diff {shlex.quote(base)}"
    return CheckResult("arch_metrics", "架构防漂移增量检查", status, summary, lines,
                       fix if status == STATUS_FAIL else "")


def check_core_gates(
    root: Path, base: str, all_changed: list[str], *, full: bool
) -> list[CheckResult]:
    results: list[CheckResult] = []
    docker_cmd = 'docker run --rm -v "$PWD:/repo" -w /repo xiaotai-host-check:24.04 bash tools/check.sh'

    # 7a: 3.0 分层边界
    boundaries = root / "tools/check_3_0_boundaries.py"
    if boundaries.is_file():
        res = run_cmd([sys.executable, str(boundaries), "--root", str(root), "--baseline-ref", base], cwd=root)
        if res.returncode != 0:
            out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
            results.append(
                CheckResult(
                    id="boundaries",
                    name="7a. 3.0 分层边界与铁律检查",
                    status=STATUS_FAIL,
                    summary="check_3_0_boundaries.py 未通过",
                    details=out[:20],
                    fix=f"python3 tools/check_3_0_boundaries.py --baseline-ref {base}",
                )
            )
        else:
            results.append(
                CheckResult("boundaries", "7a. 3.0 分层边界与铁律检查", STATUS_PASS, "3.0 边界与台账检查通过")
            )

    # 7b: 固件目录布局
    fw_layout = root / "tools/check_firmware_layout.py"
    if fw_layout.is_file():
        res = run_cmd([sys.executable, str(fw_layout), "--root", str(root), "--base", base], cwd=root)
        if res.returncode != 0:
            out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
            results.append(
                CheckResult(
                    id="firmware_layout",
                    name="7b. 固件目录布局检查",
                    status=STATUS_FAIL,
                    summary="check_firmware_layout.py 未通过",
                    details=out[:15],
                    fix=f"python3 tools/check_firmware_layout.py --base {base}",
                )
            )
        else:
            results.append(
                CheckResult("firmware_layout", "7b. 固件目录布局检查", STATUS_PASS, "固件目录布局检查通过")
            )

    # 7c: 第三方许可检查
    licenses = root / "tools/check_licenses.py"
    if licenses.is_file():
        res = run_cmd(
            [sys.executable, str(licenses), "--repo", str(root), "--base", base, "--head", "HEAD"],
            cwd=root,
        )
        if res.returncode != 0:
            out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
            results.append(
                CheckResult(
                    id="licenses",
                    name="7c. 第三方许可与来源登记",
                    status=STATUS_FAIL,
                    summary="check_licenses.py 未通过",
                    details=out[:15],
                    fix=f"python3 tools/check_licenses.py --base {base} --head HEAD  # 同步更新 THIRD_PARTY.md",
                )
            )
        else:
            results.append(
                CheckResult("licenses", "7c. 第三方许可与来源登记", STATUS_PASS, "第三方许可与来源检查通过")
            )

    # 7d: 跨目标 CMake / ESP-IDF 干净环境构建提醒
    advisory: list[str] = []
    if any(p.endswith("CMakeLists.txt") or p.endswith(".cmake") for p in all_changed):
        advisory.append("改动涉及 CMakeLists.txt/.cmake，请运行全量主机测试验证关联测试目标链接：python3 tools/run_3_0_host_tests.py")
    if any(p.startswith("firmware/esp-idf/") for p in all_changed):
        advisory.append(
            "改动涉及 firmware/esp-idf/，请用未预激活环境验证构建与 flasher_args.json："
            "env -u IDF_PATH python3 tools/build.py --board <board-id>"
        )
    if advisory and not full:
        results.append(
            CheckResult(
                id="build_env_advisory",
                name="7d. 跨目标链接与干净环境构建提醒",
                status=STATUS_WARN,
                summary=f"{len(advisory)} 项构建/链接验证提醒",
                details=advisory,
                fix="提交前按提示执行全量主机测试或 env -u IDF_PATH 构建校验",
            )
        )

    if not full:
        return results

    # --full 扩展：guardrails + pr_ready 单测 + port_contract + 3.0 主机测试 + check.sh
    for test_id, label, rel_script in (
        ("test_github_guardrails", "7e. GitHub 护栏回归单测", "tools/tests/test_github_guardrails.py"),
        ("test_pr_ready", "7f. PR 自查与文档红线单测", "tools/tests/test_pr_ready.py"),
    ):
        path = root / rel_script
        if not path.is_file():
            continue
        res = run_cmd([sys.executable, str(path)], cwd=root)
        if res.returncode != 0:
            out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
            results.append(CheckResult(test_id, label, STATUS_FAIL, f"{rel_script} 失败", out[-15:], f"python3 {rel_script}"))
        else:
            results.append(CheckResult(test_id, label, STATUS_PASS, f"{rel_script} 通过"))

    for check_id, label, rel_script, cmd_builder, fix_cmd in (
        (
            "check_port_contract",
            "7g. ⑦ 层移植契约检查",
            "tools/check_port_contract.py",
            lambda p: [sys.executable, str(p), "--report"],
            "python3 tools/check_port_contract.py --report",
        ),
        (
            "run_3_0_host_tests",
            "7h. 3.0 主机测试（CTest）",
            "tools/run_3_0_host_tests.py",
            lambda p: [sys.executable, str(p)],
            "python3 tools/run_3_0_host_tests.py",
        ),
        (
            "check_sh",
            "7i. 仓库全量门禁（tools/check.sh）",
            "tools/check.sh",
            lambda p: ["bash", str(p)],
            docker_cmd,
        ),
    ):
        script_path = root / rel_script
        if not script_path.is_file():
            continue
        reason = _missing_tool_reason(check_id)
        if reason:
            results.append(
                CheckResult(
                    id=check_id,
                    name=label,
                    status=STATUS_SKIP,
                    summary=f"跳过：{reason}",
                    fix=docker_cmd if check_id == "check_sh" else fix_cmd,
                )
            )
            continue
        res = run_cmd(cmd_builder(script_path), cwd=root)
        if res.returncode != 0:
            out = [l for l in (res.stdout + "\n" + res.stderr).splitlines() if l.strip()]
            results.append(
                CheckResult(
                    id=check_id,
                    name=label,
                    status=STATUS_FAIL,
                    summary=f"{rel_script} 未通过（退出码 {res.returncode}）",
                    details=out[-25:],
                    fix=fix_cmd,
                )
            )
        else:
            results.append(CheckResult(check_id, label, STATUS_PASS, f"{rel_script} 通过"))

    return results


def render_report(report: dict[str, object], *, use_color: bool) -> str:
    def paint(status: str, text: str) -> str:
        if not use_color:
            return text
        return f"{ANSI.get(status, '')}{text}{ANSI['RESET']}"

    lines: list[str] = []
    header = f"=== 小钛本地 PR 自查报告（基线：{report['base']}，模式：{report['mode']}） ==="
    lines.append(f"{ANSI['BOLD']}{header}{ANSI['RESET']}" if use_color else header)
    lines.append(f"改动文件数：{len(report['changed_files'])}（受保护路径：{len(report['protected_files'])}）")
    if report["needs_interface_change_label"]:
        lines.append(paint(STATUS_WARN, "标签提示：本 PR 命中受保护路径，提交 PR 时必须挂 `interface-change` 标签。"))
    lines.append("")

    for item in report["checks"]:
        status = item["status"]
        tag = paint(status, f"[{STATUS_LABEL[status]}/{status}]")
        lines.append(f"{tag} {item['name']} — {item['summary']}")
        for detail in item.get("details", []):
            lines.append(f"    {detail}")
        if item.get("fix") and status in (STATUS_FAIL, STATUS_WARN, STATUS_SKIP):
            lines.append(f"    修复/执行建议：{item['fix']}")

    summary = report["summary"]
    overall = report["overall"]
    lines.append("")
    summary_line = (
        f"总计：通过 {summary[STATUS_PASS]} | 警告 {summary[STATUS_WARN]} | "
        f"失败 {summary[STATUS_FAIL]} | 跳过 {summary[STATUS_SKIP]}  => 结论：{STATUS_LABEL[overall]}"
    )
    lines.append(paint(overall, summary_line))
    if report["mode"] != "full" and overall != STATUS_FAIL:
        lines.append(f"提示：如需推送前跑全量主机回归与 check.sh，请执行：python3 tools/check_pr_ready.py --base {shlex.quote(str(report['base']))} --full")
    return "\n".join(lines)


def run_pr_ready(
    root: Path,
    base: str,
    *,
    quick: bool = False,
    full: bool = False,
) -> tuple[int, dict[str, object]]:
    verify = git_run(root, "rev-parse", "--verify", "--quiet", f"{base}^{{commit}}")
    if verify.returncode != 0:
        return 2, {
            "base": base,
            "mode": "full" if full else ("quick" if quick else "default"),
            "overall": STATUS_FAIL,
            "error": f"无法解析基线引用 {base}，请先运行 git fetch origin",
            "summary": {STATUS_PASS: 0, STATUS_WARN: 0, STATUS_FAIL: 1, STATUS_SKIP: 0},
            "changed_files": [],
            "protected_files": [],
            "needs_interface_change_label": False,
            "checks": [],
        }

    committed, wt_files = collect_changed_files(root, base)
    all_changed = sorted(set(committed + wt_files))

    checks: list[CheckResult] = []
    checks.append(check_baseline_and_conflict(root, base, wt_files))
    checks.append(check_header_registration(root, base, all_changed))
    checks.append(check_commit_hygiene(root, base))
    checks.append(check_dco(root, base))
    checks.append(check_diff_whitespace(root, base, wt_files))
    checks.append(check_commit_refs(root, base))

    protected_res, protected_files = check_protected_paths(root, base, all_changed, wt_files)
    checks.append(protected_res)
    if any(gates.is_public_header(path) or path in {
        "tools/firmware/product_registry.py", "tools/generate_3_0_config.py",
        "tools/firmware/product_policy.py", "tools/firmware/product_policy_codegen.py",
    } for path in all_changed):
        checks.append(CheckResult(
            "product_policy", "机制与产品策略自检", STATUS_PASS,
            "请人工核对共享机制是否引入单产品交互假设、零值默认是否保守、是否覆盖异构产品验证。",
        ))

    checks.append(check_docs_redlines_gate(root, base))
    checks.append(check_c_memory_guardrails(root, base, wt_files))
    checks.append(check_test_shrinkage(root, base))
    checks.append(check_schema_newline_trap(root, base, wt_files))
    checks.extend(check_board_naming_and_matrix(root, base, all_changed, full=full, quick=quick))
    if any((directory / "tools/arch_metrics.py").is_file() for directory in (root, ROOT)):
        checks.append(check_arch_metrics(root, base))
    if (root / "tools/diagnostics/thread_inventory.py").is_file() or (root / "common/threads.json").is_file():
        checks.append(check_thread_inventory(root))
    checks.extend(check_core_gates(root, base, all_changed, full=full))

    summary = {
        s: sum(1 for c in checks if c.status == s)
        for s in (STATUS_PASS, STATUS_WARN, STATUS_FAIL, STATUS_SKIP)
    }
    if summary[STATUS_FAIL] > 0:
        overall = STATUS_FAIL
        exit_code = 1
    elif summary[STATUS_WARN] > 0:
        overall = STATUS_WARN
        exit_code = 0
    else:
        overall = STATUS_PASS
        exit_code = 0

    report: dict[str, object] = {
        "base": base,
        "mode": "full" if full else ("quick" if quick else "default"),
        "overall": overall,
        "summary": summary,
        "changed_files": all_changed,
        "protected_files": protected_files,
        "needs_interface_change_label": bool(protected_files),
        "checks": [c.to_dict() for c in checks],
    }
    return exit_code, report


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="小钛统一一键本地 PR 自查入口")
    parser.add_argument("--root", default=str(ROOT), help="仓库根目录")
    parser.add_argument("--base", help="比较基线（默认使用受保护目标分支，再尝试 origin/3.1、origin/main）")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--quick", action="store_true", help="快速模式：跳过清单全检与耗时主机回归")
    mode.add_argument("--full", action="store_true", help="全量模式：追加板卡矩阵、端口契约、主机测试与 tools/check.sh")
    parser.add_argument("--json", action="store_true", help="输出结构化 JSON 报告")
    parser.add_argument("--no-color", action="store_true", help="禁用彩色输出")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    if args.base is None:
        args.base = gates.trusted_remote_ref(root) or f"refs/remotes/{gates.DEFAULT_BASELINE}"
    if not args.base or args.base.startswith("-"):
        parser.error("无效的 --base 参数")

    code, report = run_pr_ready(root, args.base, quick=args.quick, full=args.full)

    if args.json:
        print(json.dumps(report, ensure_ascii=False, indent=2))
    elif "error" in report:
        print(f"错误：{report['error']}", file=sys.stderr)
    else:
        use_color = sys.stdout.isatty() and not args.no_color and not os.environ.get("NO_COLOR")
        print(render_report(report, use_color=use_color))
    return code


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
