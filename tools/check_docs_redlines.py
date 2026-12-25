#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""公开文档红线静态扫描（仅检查相对基线的新增行，避免误伤历史存量）。

扫描范围：
  - docs/**/*.md
  - **/README*.md（含根目录 README*.md）

红线规则：
  1. INTERNAL_TRACKING：拦截内部研发跟踪清单、复查待办、排期流水账与内部协作等待措辞
     （如“后续验证清单”“复查清单”“#999 复查”“#999 排期”“随 #999 移除”“待某方拍板/复核/同步”等；
     docs/adr/ 下保留架构决策引用 Issue 的正常语境，仅拦显式复查/验证清单与内部排期）
  2. LOCAL_PATH：拦截本机绝对路径（/Users/、/home/、C:\\Users\\、/mnt/<盘符>/）
  3. BROKEN_LINK：核查新增行中的相对 Markdown 链接目标存在，无断链

纯 Python 3 标准库实现，不依赖外部包。
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import json
import os
from pathlib import Path
import posixpath
import re
import subprocess
import sys
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
EMPTY_TREE_SHA = "4b825dc642cb6eb9a060e54bf8d69288fbee4904"

# 规则定义：(规则 ID, 简述, 正则, 是否在 docs/adr/ 下豁免)
TRACKING_PATTERNS: tuple[tuple[str, str, re.Pattern[str], bool], ...] = (
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入内部“后续验证清单”或“复查清单”",
        re.compile(r"后续验证清单|复查清单"),
        False,
    ),
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入带 Issue/PR 编号的内部复查或排期记录（如“#999 复查”“#999 排期”）",
        re.compile(r"(?<![A-Za-z0-9_])#\d+\s*(?:复查|排期)"),
        False,
    ),
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入带 Issue 编号的内部待办清单项（如“- [ ] #999 ...”）",
        re.compile(r"^\s*[-*]\s*\[\s*[xX ]?\s*\]\s*#\d+\b"),
        False,
    ),
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入“随/待/等 #N 移除/改名/迁移/调整/合入”类内部跟踪流水账",
        re.compile(
            r"(?:随|待|等|留待)\s*#\d+\s*(?:移除|改名|重命名|迁移|删除|调整|完成|合并|合入|验证|清理|落地|处理|收口)"
        ),
        True,
    ),
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入内部排期或打回返修流水账",
        re.compile(r"内部排期|研发排期|打回记录|返修记录"),
        False,
    ),
    (
        "INTERNAL_TRACKING",
        "公开文档不得写入内部协作等待或排期措辞（如“待架构同步”“待产品确认”“待研发排期”“待评审拍板”）",
        re.compile(
            r"(?<!\[)(?<!等)待(?:"
            r"(?:架构侧|产品侧|测试侧|硬件侧|应用侧|负责人|接口组|服务端|架构|产品|研发|后端|前端|云端|固件|团队|评审|内部)"
            r"(?:侧|组|团队|同学)?(?:同步|排期|拍板|复核|确认)"
            r"|[^，。；！？、\s\[\]()（）]{0,4}(?:排期|拍板|立项|合入|拆单)"
            r")"
        ),
        False,
    ),
)

LOCAL_PATH_PATTERNS: tuple[tuple[str, str, re.Pattern[str], bool], ...] = (
    (
        "LOCAL_PATH",
        "公开文档不得包含本机绝对路径（/Users/、/home/、/mnt/<盘符>/）",
        re.compile(r"(?<![A-Za-z0-9_.-])(?:/Users/|/home/|/mnt/[a-z]/)"),
        False,
    ),
    (
        "LOCAL_PATH",
        "公开文档不得包含 Windows 本机绝对路径（如 C:\\Users\\）",
        re.compile(r"\b[A-Za-z]:[\\/](?:Users|xiaotai|Program Files)[\\/]", re.IGNORECASE),
        False,
    ),
)

ALL_TEXT_RULES = TRACKING_PATTERNS + LOCAL_PATH_PATTERNS

LINK_RE = re.compile(r"!?\[[^\]]*\]\(([^)\s]+)(?:\s+(?:\"[^\"]*\"|'[^']*'))?\)")
INLINE_CODE_RE = re.compile(r"`[^`]*`")
FENCE_RE = re.compile(r"^\s*(`{3,}|~{3,})")
HUNK_RE = re.compile(r"^@@ -\d+(?:,\d+)? \+(\d+)(?:,(\d+))? @@")


@dataclass(frozen=True)
class DocFinding:
    rule: str
    path: str
    line: int
    message: str
    excerpt: str = ""

    def render(self) -> str:
        where = f"{self.path}:{self.line}" if self.line else self.path
        suffix = f" -> {self.excerpt}" if self.excerpt else ""
        return f"[{self.rule}] {where}: {self.message}{suffix}"

    def to_dict(self) -> dict[str, object]:
        return {
            "rule": self.rule,
            "path": self.path,
            "line": self.line,
            "message": self.message,
            "excerpt": self.excerpt,
        }


def normalize(path: str) -> str:
    text = path.replace("\\", "/").strip()
    if len(text) >= 2 and text[0] == '"' and text[-1] == '"':
        text = text[1:-1]
    while text.startswith("./"):
        text = text[2:]
    return text.lstrip("/")


def is_target_doc(path: str) -> bool:
    norm = normalize(path)
    if not norm.lower().endswith(".md"):
        return False
    if norm.startswith("docs/"):
        return True
    name = norm.rsplit("/", 1)[-1]
    return name.upper().startswith("README")


def _git_run(root: Path, *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["git", "-c", "core.quotepath=false", "-C", str(root), *args],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        check=False,
    )


def _rev_commit(root: Path, ref: str) -> str | None:
    res = _git_run(root, "rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}")
    if res.returncode == 0 and res.stdout.strip():
        return res.stdout.strip()
    return None


def resolve_auto_base(root: Path) -> str | None:
    """自动解析基线引用，避免 CI 浅克隆退化为空扫，并兼容 0 提交空仓库。

    优先级：
      1. origin/3.0（若存在且与 HEAD 有共同祖先或本身就是目标分支）
      2. origin/$GITHUB_BASE_REF 或 $GITHUB_BASE_REF（CI 环境变量指定）
      3. 若 HEAD 为双亲合并提交（如 GitHub Actions pull_request 默认浅克隆），取 HEAD^1
      4. 本地 3.0 或 FETCH_HEAD（仅当指向不同于 HEAD 的提交，防止浅克隆空扫）
      5. HEAD~1（若存在）
      6. None（仅检查相对 HEAD 或空树的未提交/暂存改动）
    """
    head_sha = _rev_commit(root, "HEAD")
    if head_sha is None:
        return None

    if _rev_commit(root, "origin/3.0") is not None:
        return "origin/3.0"

    env_base = os.environ.get("GITHUB_BASE_REF", "").strip()
    if env_base:
        for ref in (f"origin/{env_base}", env_base):
            sha = _rev_commit(root, ref)
            if sha is not None and sha != head_sha:
                return ref

    # GitHub Actions pull_request 浅克隆签出的是双亲合并提交（HEAD^1 为基线，HEAD^2 为 PR 顶端）
    if _rev_commit(root, "HEAD^2") is not None and _rev_commit(root, "HEAD^1") is not None:
        return "HEAD^1"

    for ref in ("3.0", "FETCH_HEAD"):
        sha = _rev_commit(root, ref)
        if sha is not None and sha != head_sha:
            return ref

    if _rev_commit(root, "HEAD~1") is not None:
        return "HEAD~1"

    return None


def _compute_fenced_lines(text: str) -> set[int]:
    fenced: set[int] = set()
    fence_char = ""
    fence_len = 0
    for lineno, line in enumerate(text.splitlines(), 1):
        m = FENCE_RE.match(line)
        if not fence_char:
            if m:
                fence_char = m.group(1)[0]
                fence_len = len(m.group(1))
                fenced.add(lineno)
        else:
            fenced.add(lineno)
            if m and m.group(1)[0] == fence_char and len(m.group(1)) >= fence_len:
                rest = line[m.end():].strip()
                if not rest:
                    fence_char = ""
                    fence_len = 0
    return fenced


def _read_doc_content(root: Path, rel_path: str, head_ref: str | None) -> str | None:
    if head_ref is None:
        full = root / rel_path
        if not full.is_file():
            return None
        try:
            return full.read_text(encoding="utf-8", errors="replace")
        except OSError:
            return None
    res = _git_run(root, "show", f"{head_ref}:{rel_path}")
    if res.returncode != 0:
        return None
    return res.stdout


def _target_exists(root: Path, resolved_rel: str, head_ref: str | None) -> bool:
    if resolved_rel in (".", ""):
        return True
    if resolved_rel.startswith(".."):
        return False
    if head_ref is None:
        return (root / resolved_rel).exists()
    res = _git_run(root, "cat-file", "-e", f"{head_ref}:{resolved_rel}")
    return res.returncode == 0


def parse_added_lines(diff_text: str) -> dict[str, list[tuple[int, str]]]:
    """解析 git diff -U0 输出，返回 {rel_path: [(new_lineno, line_text), ...]}。"""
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


def collect_added_doc_lines(
    root: Path,
    base: str | None,
    head_ref: str | None = None,
) -> dict[str, list[tuple[int, str]]]:
    """收集相对 base 的新增文档行（启用 -M 重命名检测，纯 git mv 不误报）。

    - 指定 head_ref 时：严格比较 base...head_ref（回退 base..head_ref），不读工作树。
    - 未指定 head_ref 时：比较 merge-base(base, HEAD) 到当前工作树（0 提交空仓库回退空树），
      并包含未跟踪的新增文档。
    """
    if head_ref is not None:
        if not base:
            raise ValueError("指定 --head 时必须同时提供 --base")
        diff_res = _git_run(
            root, "diff", "-M", "-U0", f"{base}...{head_ref}", "--", "*.md"
        )
        if diff_res.returncode != 0:
            diff_res = _git_run(
                root, "diff", "-M", "-U0", f"{base}..{head_ref}", "--", "*.md"
            )
            if diff_res.returncode != 0:
                raise RuntimeError(diff_res.stderr.strip() or f"git diff {base}..{head_ref} 失败")
        raw_added = parse_added_lines(diff_res.stdout)
        return {p: lines for p, lines in raw_added.items() if is_target_doc(p)}

    has_head = _rev_commit(root, "HEAD") is not None
    if not has_head:
        diff_base = EMPTY_TREE_SHA
    else:
        diff_base = "HEAD"
        if base:
            mb = _git_run(root, "merge-base", base, "HEAD")
            if mb.returncode == 0 and mb.stdout.strip():
                diff_base = mb.stdout.strip()
            else:
                diff_base = base

    diff_res = _git_run(root, "diff", "-M", "-U0", diff_base, "--", "*.md")
    if diff_res.returncode != 0:
        raise RuntimeError(diff_res.stderr.strip() or f"git diff {diff_base} 失败")
    added = {p: lines for p, lines in parse_added_lines(diff_res.stdout).items() if is_target_doc(p)}

    # 扫描工作树中未跟踪的新增文档文件（含中文路径）
    untracked = _git_run(root, "ls-files", "--others", "--exclude-standard", "--", "*.md")
    if untracked.returncode == 0:
        for rel_path in untracked.stdout.splitlines():
            norm = normalize(rel_path)
            if not norm or not is_target_doc(norm) or norm in added:
                continue
            full = root / norm
            if full.is_file():
                text = full.read_text(encoding="utf-8", errors="replace")
                added[norm] = [(idx, line) for idx, line in enumerate(text.splitlines(), 1)]

    return added


def scan_added_lines(
    root: Path,
    added_by_file: dict[str, list[tuple[int, str]]],
    *,
    head_ref: str | None = None,
) -> list[DocFinding]:
    findings: list[DocFinding] = []
    for rel_path in sorted(added_by_file):
        if not is_target_doc(rel_path):
            continue
        is_adr = rel_path.startswith("docs/adr/")
        full_text = _read_doc_content(root, rel_path, head_ref)
        fenced_lines = _compute_fenced_lines(full_text) if full_text is not None else set()
        base_dir = posixpath.dirname(rel_path)

        for lineno, line in added_by_file[rel_path]:
            # 1-2: 文本红线规则（同一行同类规则只报首个命中，避免重复刷屏）
            hit_rules: set[str] = set()
            for rule_id, msg, regex, exempt_adr in ALL_TEXT_RULES:
                if rule_id in hit_rules:
                    continue
                if exempt_adr and is_adr:
                    continue
                m = regex.search(line)
                if m:
                    hit_rules.add(rule_id)
                    findings.append(
                        DocFinding(
                            rule=rule_id,
                            path=rel_path,
                            line=lineno,
                            message=msg,
                            excerpt=line.strip()[:120],
                        )
                    )

            # 3: 相对 Markdown 链接断链核查（跳过代码块与行内代码）
            if lineno in fenced_lines:
                continue
            cleaned = INLINE_CODE_RE.sub("", line)
            for m in LINK_RE.finditer(cleaned):
                raw_target = m.group(1).strip("<>")
                if not raw_target:
                    continue
                if raw_target.startswith(("http://", "https://", "mailto:", "tel:", "ftp://", "data:", "#", "/")):
                    continue
                if any(ch in raw_target for ch in ("<", ">", "{", "}")):
                    continue
                path_part = unquote(raw_target.split("#", 1)[0].split("?", 1)[0]).strip()
                if not path_part:
                    continue
                resolved = posixpath.normpath(posixpath.join(base_dir, path_part))
                if not _target_exists(root, resolved, head_ref):
                    findings.append(
                        DocFinding(
                            rule="BROKEN_LINK",
                            path=rel_path,
                            line=lineno,
                            message=f"相对 Markdown 链接目标不存在：{raw_target}（解析为 {resolved}）",
                            excerpt=raw_target,
                        )
                    )
    return findings


def check_docs_redlines(
    root: Path,
    base: str | None,
    head_ref: str | None = None,
) -> list[DocFinding]:
    added = collect_added_doc_lines(root, base=base, head_ref=head_ref)
    return scan_added_lines(root, added, head_ref=head_ref)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="公开文档红线静态扫描（仅检查相对基线的新增行）")
    parser.add_argument("--root", default=str(ROOT), help="仓库根目录")
    parser.add_argument("--base", default=None, help="比较基线，例如 origin/3.0；省略时自动解析")
    parser.add_argument("--head", default=None, help="可选目标提交；省略时同时检查已提交改动与工作树改动")
    parser.add_argument("--json", action="store_true", help="以 JSON 格式输出结果")
    args = parser.parse_args(argv)

    root = Path(args.root).resolve()
    base = args.base
    if base is not None:
        if _rev_commit(root, base) is None:
            msg = f"无法解析基线引用 {base}，请先执行 git fetch origin 3.0"
            if args.json:
                print(json.dumps({"ok": False, "error": msg, "findings": []}, ensure_ascii=False))
            else:
                print(msg, file=sys.stderr)
            return 2
    else:
        base = resolve_auto_base(root)

    try:
        findings = check_docs_redlines(root, base=base, head_ref=args.head)
    except (OSError, RuntimeError, ValueError) as exc:
        if args.json:
            print(json.dumps({"ok": False, "error": str(exc), "findings": []}, ensure_ascii=False))
        else:
            print(f"公开文档红线检查执行失败：{exc}", file=sys.stderr)
        return 2

    if args.json:
        print(
            json.dumps(
                {
                    "ok": not findings,
                    "base": base or ("HEAD" if _rev_commit(root, "HEAD") else "EMPTY_TREE"),
                    "head": args.head or "WORKTREE",
                    "findings": [f.to_dict() for f in findings],
                },
                ensure_ascii=False,
            )
        )
    elif findings:
        print(f"公开文档红线检查失败（共 {len(findings)} 处）：", file=sys.stderr)
        for item in findings:
            print(f"  {item.render()}", file=sys.stderr)
        print(
            "修复建议：公开文档只写“能做什么 / 怎么用 / 怎么开发”，移除内部跟踪清单、排期、协作等待措辞与本机路径，并修复断链。",
            file=sys.stderr,
        )
    else:
        base_label = base or ("HEAD" if _rev_commit(root, "HEAD") else "EMPTY_TREE")
        scope = f"{base_label}..{args.head}" if args.head else f"{base_label}..WORKTREE"
        print(f"公开文档红线检查通过（范围：{scope}）")

    return 1 if findings else 0


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    raise SystemExit(main())
