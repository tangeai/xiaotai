import os
import subprocess
import tempfile
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / ".github/scripts"))
import host_ci


class HostCI(unittest.TestCase):
    def test_only_plain_docs(self):
        doc = b"docs/guide.md"
        self.assertTrue(host_ci.docs_only([doc, "docs/目录/page.md".encode()]))
        for path in (b"README.md", b"docs/build.sh", b"docs/x.yml", b"docs/x.c",
                     b"docs/AGENTS.md", b"docs/a\nb.md", b"tools/tests/test.py"):
            self.assertFalse(host_ci.docs_only([doc, path]))
        self.assertFalse(host_ci.docs_only([]))

    def test_scope_from_git(self):
        with tempfile.TemporaryDirectory() as work:
            def git(*args):
                return subprocess.check_output(
                    ["git", "-c", "user.name=Test", "-c", "user.email=test@example.org",
                     "-c", "commit.gpgsign=false", *args], cwd=work, text=True).strip()

            def scope(event="pull_request"):
                git("add", "-A")
                git("commit", "-qm", "change")
                env = dict(os.environ, GITHUB_EVENT_NAME=event, BASE_SHA="HEAD^", HEAD_SHA="HEAD")
                return subprocess.check_output(
                    [sys.executable, host_ci.__file__, "scope"], cwd=work, env=env, text=True
                ).strip()

            git("init", "-q")
            source = Path(work, "code.c")
            source.write_text("text")
            git("add", ".")
            git("commit", "-qm", "initial")
            doc = Path(work, "docs/guide.md")
            doc.parent.mkdir()
            source.rename(doc)
            self.assertEqual(scope(), "docs=false")
            doc.write_text("new")
            self.assertEqual(scope(), "docs=true")
            doc.unlink()
            self.assertEqual(scope(), "docs=true")
            doc.write_text("push")
            self.assertEqual(scope("push"), "docs=false")
            doc.chmod(0o755)
            self.assertEqual(scope(), "docs=false")

    def test_discovery_partition(self):
        sys.path.insert(0, str(ROOT / "tools/tests"))
        modules = {name.split(".")[0] for name in host_ci.REPLAYS}
        suite = unittest.TestLoader().loadTestsFromNames(sorted(modules | {"test_repository_layout"}))
        ids = [case.id() for case in host_ci.cases(suite)]
        self.assertTrue(host_ci.REPLAYS <= set(ids))
        remaining = [name for name in ids if name not in host_ci.REPLAYS]
        self.assertTrue(any(name.startswith("test_repository_layout.") for name in remaining))
        self.assertIn("test_dual_script_host.DualScriptHost.test_bundle_permissions_and_versions", remaining)
        self.assertFalse(any("_FailedTest" in name for name in ids))


if __name__ == "__main__":
    unittest.main()
