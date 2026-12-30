#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check that pull-request commits carry a matching DCO Signed-off-by line."""

from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path

SIGN_OFF_PREFIX = "signed-off-by:"
GITHUB_MERGE_EMAILS = {
    "noreply@github.com",
    "github@localhost",
}


def git(repo: Path, *args: str) -> str:
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
        encoding="utf-8",
    )
    return result.stdout


def parse_signoffs(message: str) -> list[tuple[str, str]]:
    found = []
    for raw in message.splitlines():
        line = raw.strip()
        if not line.lower().startswith(SIGN_OFF_PREFIX):
            continue
        value = line.split(":", 1)[1].strip()
        if "<" not in value or not value.endswith(">"):
            continue
        name, email = value.rsplit("<", 1)
        found.append((name.strip(), email[:-1].strip()))
    return found


def is_merge_commit(parents: str) -> bool:
    return len(parents.split()) >= 2


def is_github_generated_merge(author_name: str, author_email: str, subject: str) -> bool:
    email = author_email.strip().lower()
    name = author_name.strip().lower()
    merge_subject = subject.startswith("Merge ")
    github_author = email in GITHUB_MERGE_EMAILS or name == "github"
    return merge_subject and github_author


def commits_in_range(repo: Path, base: str, head: str) -> list[str]:
    output = git(repo, "rev-list", "--reverse", f"{base}..{head}")
    return [line for line in output.splitlines() if line]


def check_commit(repo: Path, sha: str) -> str | None:
    meta = git(
        repo,
        "show",
        "-s",
        "--format=%an%n%ae%n%P%n%s%n%B",
        sha,
    )
    lines = meta.splitlines()
    author_name = lines[0]
    author_email = lines[1]
    parents = lines[2]
    subject = lines[3]
    message = "\n".join(lines[4:])
    if is_merge_commit(parents) or is_github_generated_merge(
        author_name, author_email, subject
    ):
        return None
    signoffs = parse_signoffs(message)
    author_email_norm = author_email.strip().lower()
    author_name_norm = " ".join(author_name.split())
    for name, email in signoffs:
        if email.lower() == author_email_norm and " ".join(name.split()) == author_name_norm:
            return None
    short = sha[:12]
    if not signoffs:
        return (
            f"{short} ({subject}) 缺少 Signed-off-by。"
            f" 作者应为 {author_name} <{author_email}>。"
        )
    return (
        f"{short} ({subject}) 的 Signed-off-by 与作者不匹配。"
        f" 作者是 {author_name} <{author_email}>。"
    )


HINT = """
DCO 检查失败。每个非合并提交都需要与作者姓名、邮箱一致的签名行：
  Signed-off-by: 姓名 <邮箱>
新提交请使用：
  git commit -s
已有提交可补签：
  git rebase --signoff <base>
然后强制推送到你的 PR 分支。合并提交和 GitHub 自动生成的 merge commit 不检查。
规则见 docs/licensing.md 与根目录 DCO 文件。
""".strip()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="检查 PR 提交的 DCO Signed-off-by")
    parser.add_argument("--repo", default=".", help="仓库路径")
    parser.add_argument("--base", required=True, help="比较基线，例如 origin/3.0")
    parser.add_argument("--head", default="HEAD", help="PR 顶端提交")
    args = parser.parse_args(argv)
    repo = Path(args.repo).resolve()
    failures = []
    for sha in commits_in_range(repo, args.base, args.head):
        problem = check_commit(repo, sha)
        if problem:
            failures.append(problem)
    if failures:
        print("DCO check failed:", file=sys.stderr)
        for item in failures:
            print(f"  {item}", file=sys.stderr)
        print(HINT, file=sys.stderr)
        return 1
    print("DCO check passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
