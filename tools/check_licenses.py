#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check third-party provenance updates and prohibited license declarations."""

from __future__ import annotations

import argparse
import re
import subprocess
import sys
from pathlib import Path

LICENSE_NAME = re.compile(r"^(LICENSE|COPYING|NOTICE)", re.IGNORECASE)
POLICY_DOC_NAMES = {
    "docs/licensing.md",
    "docs/licensing.en.md",
    "CONTRIBUTING.md",
    "CONTRIBUTING.en.md",
    "THIRD_PARTY.md",
    "THIRD_PARTY.en.md",
    "DCO",
    "tools/check_licenses.py",
    "tools/check_dco.py",
    "tools/tests/test_check_licenses.py",
    "tools/tests/test_check_dco.py",
}
GPL_TEXT = (
    "GNU General Public License",
    "GNU Affero",
    "Server Side Public License",
)
LGPL_TEXT = (
    "GNU Lesser General Public License",
    "GNU Library General Public License",
)
SPDX_LINE = re.compile(r"SPDX-License-Identifier:\s*(.+)", re.IGNORECASE)


def git(repo: Path, *args: str) -> str:
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    return result.stdout


def changed_files(repo: Path, base: str, head: str) -> list[tuple[str, str]]:
    output = git(repo, "diff", "--name-status", "--find-renames", f"{base}...{head}")
    rows = []
    for line in output.splitlines():
        if not line.strip():
            continue
        parts = line.split("\t")
        status = parts[0]
        path = parts[-1]
        rows.append((status, path.replace("\\", "/")))
    return rows


def is_license_sidecar(path: str) -> bool:
    return bool(LICENSE_NAME.match(Path(path).name))


def is_vendor_tree(path: str) -> bool:
    parts = Path(path).parts
    return "third_party" in parts or "vendor" in parts


def is_policy_doc(path: str) -> bool:
    return path in POLICY_DOC_NAMES


def read_text(repo: Path, path: str) -> str | None:
    file_path = repo / path
    if not file_path.is_file():
        return None
    data = file_path.read_bytes()
    if b"\0" in data:
        return None
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        return data.decode("utf-8", errors="replace")


def spdx_tokens(text: str) -> list[str]:
    tokens = []
    for match in SPDX_LINE.finditer(text):
        expr = match.group(1)
        tokens.extend(re.findall(r"[A-Za-z0-9.+-]+", expr))
    return tokens


def classify_license_text(text: str) -> tuple[bool, bool]:
    """Return (prohibited, lgpl_warning)."""
    prohibited = False
    lgpl = False
    stripped_for_gpl = text.replace("GNU Lesser General Public License", "")
    stripped_for_gpl = stripped_for_gpl.replace("GNU Library General Public License", "")
    if any(marker in stripped_for_gpl for marker in GPL_TEXT):
        prohibited = True
    if any(marker in text for marker in LGPL_TEXT):
        lgpl = True
    for token in spdx_tokens(text):
        upper = token.upper()
        if upper.startswith("LGPL"):
            lgpl = True
        elif upper.startswith("GPL") or upper.startswith("AGPL") or upper.startswith("SSPL"):
            prohibited = True
    if re.search(r"\bSSPL-1\.0\b", text):
        prohibited = True
    return prohibited, lgpl


def inventory_hits(repo: Path) -> list[str]:
    hits = []
    listed = git(repo, "ls-files")
    for path in listed.splitlines():
        if is_policy_doc(path):
            continue
        text = read_text(repo, path)
        if text is None:
            continue
        prohibited, lgpl = classify_license_text(text)
        if prohibited:
            hits.append(path)
        elif lgpl:
            hits.append(f"{path} (LGPL)")
    return hits


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="检查第三方来源登记和禁止许可")
    parser.add_argument("--repo", default=".", help="仓库路径")
    parser.add_argument("--base", help="比较基线，例如 origin/3.1")
    parser.add_argument("--head", default="HEAD", help="PR 顶端提交")
    parser.add_argument(
        "--inventory",
        action="store_true",
        help="列出当前仓库中已有的 GPL/AGPL/SSPL/LGPL 文本命中，不作为 PR 失败条件",
    )
    args = parser.parse_args(argv)
    repo = Path(args.repo).resolve()
    if args.inventory:
        hits = inventory_hits(repo)
        if not hits:
            print("No existing GPL/AGPL/SSPL/LGPL declarations found")
            return 0
        print("Existing license-text hits:")
        for path in hits:
            print(f"  {path}")
        return 0
    if not args.base:
        parser.error("--base is required unless --inventory is set")

    changes = changed_files(repo, args.base, args.head)
    changed_paths = {path for _, path in changes}
    third_party_updated = "THIRD_PARTY.md" in changed_paths
    provenance_paths = [
        path
        for status, path in changes
        if not status.startswith("D") and (is_license_sidecar(path) or is_vendor_tree(path))
    ]
    failures = []
    warnings = []
    if provenance_paths and not third_party_updated:
        failures.append(
            "本次改动了许可证文件或 third_party/、vendor/ 目录，但没有同时更新 THIRD_PARTY.md："
        )
        failures.extend(f"  {path}" for path in provenance_paths)

    added = [path for status, path in changes if status.startswith("A")]
    for path in added:
        if is_policy_doc(path):
            continue
        text = read_text(repo, path)
        if text is None:
            continue
        prohibited, lgpl = classify_license_text(text)
        if prohibited:
            failures.append(
                f"{path} 含有 GPL/AGPL/SSPL 许可声明，默认禁止引入。见 docs/licensing.md。"
            )
        elif lgpl:
            warnings.append(
                f"{path} 含有 LGPL 许可声明，须维护者逐个审批后才能合入。见 docs/licensing.md。"
            )

    for warning in warnings:
        print(f"WARNING: {warning}")
    if failures:
        print("Third-party license check failed:", file=sys.stderr)
        for item in failures:
            print(item, file=sys.stderr)
        return 1
    print("Third-party license check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
