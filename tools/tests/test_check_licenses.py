# SPDX-License-Identifier: MIT
"""Third-party license and provenance checks for pull requests."""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "tools" / "check_licenses.py"


def git_env():
    env = os.environ.copy()
    for key in (
        "GIT_AUTHOR_NAME",
        "GIT_AUTHOR_EMAIL",
        "GIT_COMMITTER_NAME",
        "GIT_COMMITTER_EMAIL",
    ):
        env.pop(key, None)
    return env


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
        env=git_env(),
    )


def init_repo(path):
    git(path, "init")
    git(path, "config", "user.name", "Ada Lovelace")
    git(path, "config", "user.email", "ada@example.com")
    git(path, "config", "commit.gpgsign", "false")
    (path / "README").write_text("base\n", encoding="utf-8")
    (path / "THIRD_PARTY.md").write_text("# third party\n", encoding="utf-8")
    git(path, "add", "README", "THIRD_PARTY.md")
    git(path, "commit", "-m", "base")
    git(path, "branch", "-M", "main")
    git(path, "checkout", "-b", "topic")


def run_check(repo):
    return subprocess.run(
        [sys.executable, str(SCRIPT), "--repo", str(repo), "--base", "main", "--head", "HEAD"],
        capture_output=True,
        text=True,
    )


class CheckLicensesTest(unittest.TestCase):
    def test_new_license_file_requires_third_party_update(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            (repo / "LICENSE.vendor").write_text("MIT\n", encoding="utf-8")
            git(repo, "add", "LICENSE.vendor")
            git(repo, "commit", "-m", "add license")
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("THIRD_PARTY.md", result.stderr + result.stdout)

    def test_new_license_file_with_third_party_update_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            (repo / "vendor").mkdir()
            (repo / "vendor" / "LICENSE").write_text("MIT\n", encoding="utf-8")
            (repo / "THIRD_PARTY.md").write_text("# third party\nupdated\n", encoding="utf-8")
            git(repo, "add", "vendor/LICENSE", "THIRD_PARTY.md")
            git(repo, "commit", "-m", "add vendor")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def test_new_third_party_tree_requires_third_party_update(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            dest = repo / "third_party" / "lib"
            dest.mkdir(parents=True)
            (dest / "code.c").write_text("int x;\n", encoding="utf-8")
            git(repo, "add", "third_party/lib/code.c")
            git(repo, "commit", "-m", "vendor code")
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("THIRD_PARTY.md", result.stderr + result.stdout)

    def test_new_gpl_declaration_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            (repo / "copied.c").write_text(
                "/* SPDX-License-Identifier: GPL-2.0-only */\n"
                "/* under the terms of the GNU General Public License */\n",
                encoding="utf-8",
            )
            git(repo, "add", "copied.c")
            git(repo, "commit", "-m", "gpl file")
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            combined = result.stderr + result.stdout
            self.assertIn("copied.c", combined)
            self.assertRegex(combined, r"GPL|GNU General Public License")

    def test_new_agpl_or_sspl_declaration_fails(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            (repo / "server.c").write_text(
                "GNU Affero General Public License\nServer Side Public License\n",
                encoding="utf-8",
            )
            git(repo, "add", "server.c")
            git(repo, "commit", "-m", "agpl file")
            result = run_check(repo)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("server.c", result.stderr + result.stdout)

    def test_new_lgpl_declaration_warns_without_failing(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            (repo / "lib.c").write_text(
                "SPDX-License-Identifier: LGPL-2.1-or-later\n"
                "GNU Lesser General Public License\n",
                encoding="utf-8",
            )
            git(repo, "add", "lib.c")
            git(repo, "commit", "-m", "lgpl file")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            combined = result.stderr + result.stdout
            self.assertIn("LGPL", combined)
            self.assertRegex(combined, r"审批|approv")

    def test_existing_gpl_file_is_not_retroactive(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            git(repo, "init")
            git(repo, "config", "user.name", "Ada Lovelace")
            git(repo, "config", "user.email", "ada@example.com")
            git(repo, "config", "commit.gpgsign", "false")
            (repo / "legacy.c").write_text(
                "GNU General Public License\n", encoding="utf-8"
            )
            (repo / "THIRD_PARTY.md").write_text("# third party\n", encoding="utf-8")
            git(repo, "add", "legacy.c", "THIRD_PARTY.md")
            git(repo, "commit", "-m", "base")
            git(repo, "branch", "-M", "main")
            git(repo, "checkout", "-b", "topic")
            (repo / "ok.c").write_text("int y;\n", encoding="utf-8")
            git(repo, "add", "ok.c")
            git(repo, "commit", "-m", "unrelated")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)

    def test_policy_docs_may_name_prohibited_licenses(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            init_repo(repo)
            docs = repo / "docs"
            docs.mkdir()
            (docs / "licensing.md").write_text(
                "禁止引入 GNU General Public License 与 GNU Affero 代码。\n",
                encoding="utf-8",
            )
            git(repo, "add", "docs/licensing.md")
            git(repo, "commit", "-m", "policy")
            result = run_check(repo)
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)


if __name__ == "__main__":
    unittest.main()
