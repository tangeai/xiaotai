# SPDX-License-Identifier: MIT
"""DCO Signed-off-by checks for pull-request commits."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "check_dco.py"


def git(repo, *args, check=True):
    return subprocess.run(
        ["git", "-C", str(repo), *args],
        check=check,
        capture_output=True,
        text=True,
    )


def init_repo(path):
    git(path, "init")
    git(path, "config", "user.name", "Ada Lovelace")
    git(path, "config", "user.email", "ada@example.com")
    git(path, "config", "commit.gpgsign", "false")
    (path / "README").write_text("base\n", encoding="utf-8")
    git(path, "add", "README")
    git(path, "commit", "-m", "base")
    git(path, "branch", "-M", "main")


def run_check(repo, base="main"):
    return subprocess.run(
        [sys.executable, str(SCRIPT), "--repo", str(repo), "--base", base, "--head", "HEAD"],
        capture_output=True,
        text=True,
    )


class CheckDcoTest(unittest.TestCase):
    def test_signed_commit_matching_author_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            git(repo, "checkout", "-b", "topic")
            (repo / "file.txt").write_text("ok\n", encoding="utf-8")
            git(repo, "add", "file.txt")
            git(repo, "commit", "-s", "-m", "add file")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def test_missing_signoff_fails_with_rebase_hint(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            git(repo, "checkout", "-b", "topic")
            (repo / "file.txt").write_text("no sign\n", encoding="utf-8")
            git(repo, "add", "file.txt")
            git(repo, "commit", "-m", "unsigned")
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            combined = result.stderr + result.stdout
            self.assertIn("Signed-off-by", combined)
            self.assertIn("git rebase --signoff", combined)

    def test_signoff_must_match_author_email(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            git(repo, "checkout", "-b", "topic")
            (repo / "file.txt").write_text("mismatch\n", encoding="utf-8")
            git(repo, "add", "file.txt")
            git(
                repo,
                "commit",
                "-m",
                "wrong signoff\n\nSigned-off-by: Other Person <other@example.com>",
            )
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("ada@example.com", result.stderr + result.stdout)

    def test_merge_commit_is_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            git(repo, "checkout", "-b", "topic")
            (repo / "topic.txt").write_text("topic\n", encoding="utf-8")
            git(repo, "add", "topic.txt")
            git(repo, "commit", "-s", "-m", "topic change")
            git(repo, "checkout", "main")
            (repo / "main.txt").write_text("main\n", encoding="utf-8")
            git(repo, "add", "main.txt")
            git(repo, "commit", "-s", "-m", "main change")
            git(repo, "checkout", "topic")
            git(repo, "merge", "--no-ff", "-m", "Merge branch 'main' into topic", "main")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def test_github_generated_merge_commit_is_skipped(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            git(repo, "checkout", "-b", "topic")
            (repo / "topic.txt").write_text("topic\n", encoding="utf-8")
            git(repo, "add", "topic.txt")
            git(repo, "commit", "-s", "-m", "topic change")
            git(repo, "checkout", "main")
            git(repo, "checkout", "-b", "github-merge")
            git(
                repo,
                "merge",
                "--no-ff",
                "-m",
                "Merge pull request #1 from example/topic",
                "topic",
            )
            git(repo, "config", "user.name", "GitHub")
            git(repo, "config", "user.email", "noreply@github.com")
            git(repo, "commit", "--amend", "--reset-author", "--no-edit")
            result = run_check(repo, base="main")
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)


if __name__ == "__main__":
    unittest.main()
