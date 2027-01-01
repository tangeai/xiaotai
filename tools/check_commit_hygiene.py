#!/usr/bin/env python3
"""检查已跟踪文件中的密钥与未登记二进制，可逐提交检查新增或改写的 Git 对象。"""

from __future__ import annotations

import argparse
import subprocess
import sys
from functools import lru_cache
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import github_guardrails as gates  # noqa: E402


FILE_LIMIT = 512 * 1024
DOC_IMAGE_LIMIT = 2 * 1024 * 1024
DOC_IMAGE_SUFFIXES = (".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg")


def scan_history(root: Path, base: str) -> list[str]:
    """逐笔检查 base..HEAD。合并提交只查相对所有父提交都变更的路径。"""
    # 只信任基线的来源清单，避免中间提交同时替换库与登记值后再恢复。
    @lru_cache(maxsize=None)
    def baseline_text(path: str) -> str:
        return subprocess.check_output(
            ["git", "cat-file", "blob", f"{base}:{path}"], cwd=root, encoding="utf-8",
        )

    findings = []
    commits = subprocess.check_output(
        ["git", "rev-list", "--reverse", f"{base}..HEAD", "--"], cwd=root, text=True, encoding="utf-8",
    )
    for commit in commits.splitlines():
        # 禁用重命名检测，确保改名为禁用后缀也能命中。-z 保留中文及换行等路径字符。
        raw = subprocess.check_output(
            ["git", "diff-tree", "--root", "-r", "-c", "--raw", "--no-abbrev",
             "--no-renames", "--no-commit-id", "-z", commit], cwd=root,
        )
        records = iter(raw.split(b"\0"))
        blobs = []
        for record in records:
            if not record:
                continue
            path = next(records).decode("utf-8", "surrogateescape")
            # raw 格式依次列出各父提交和结果的 mode、对象 ID，最后是状态。
            fields = record.split()
            parent_count = record.count(b":")
            mode = fields[parent_count]
            if mode in (b"000000", b"160000"):  # 删除或子模块
                continue
            blobs.append((fields[-2], path))
        if not blobs:
            continue
        sizes = subprocess.check_output(
            ["git", "cat-file", "--batch-check=%(objectsize)"], cwd=root,
            input=b"".join(oid + b"\n" for oid, _ in blobs),
        ).splitlines()
        for (oid, path), size in zip(blobs, sizes):
            if path in gates.REGISTERED_LIBRARIES:
                cmd = ["git", "cat-file", "blob", oid.decode("ascii")]
                with subprocess.Popen(cmd, cwd=root, stdout=subprocess.PIPE) as proc:
                    errors = gates.scan_library(path, proc.stdout, baseline_text)
                    if proc.wait():
                        raise subprocess.CalledProcessError(proc.returncode, cmd)
                findings.extend(f"{commit[:12]} {item}" for item in errors)
                continue
            errors = gates.scan_binary_path(path, tracked=False)
            image = path.startswith("docs/") and path.lower().endswith(DOC_IMAGE_SUFFIXES)
            limit = DOC_IMAGE_LIMIT if image else FILE_LIMIT
            if int(size) > limit:
                errors.append(f"{path}: {int(size)} 字节，超过 {limit} 字节上限")
            findings.extend(f"{commit[:12]} {item}" for item in errors)
    return findings


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", default=str(gates.ROOT))
    parser.add_argument("--base", help="逐提交检查 BASE..HEAD，例如 origin/3.1")
    args = parser.parse_args(argv)
    root = Path(args.root)
    findings = gates.scan_repository(root)
    if args.base:
        try:
            findings.extend(scan_history(root, args.base))
        except (subprocess.CalledProcessError, ValueError) as exc:
            parser.error(f"无法检查 {args.base}..HEAD 的提交对象：{exc}")
    if findings:
        sys.stderr.write("提交卫生检查失败：\n")
        for item in findings:
            sys.stderr.write(f"  {item}\n")
        return 1
    print("提交卫生检查通过")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
