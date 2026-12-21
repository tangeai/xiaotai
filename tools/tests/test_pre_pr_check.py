"""Exercise the CLI in an isolated repository with stand-in CI commands."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "pre_pr_check.py"


class PrePR(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.tools = self.root / "tools"
        self.tools.mkdir()
        shutil.copy(SCRIPT, self.tools)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
        self.git("init", "-q")
        self.git("config", "user.name", "Tester")
        self.git("config", "user.email", "test@example.org")
        self.git("config", "core.hooksPath", ".git/hooks")
        self.git("add", ".")
        self.git("commit", "-qm", "base")
        self.git("update-ref", "refs/remotes/origin/3.0", "HEAD")

    def git(self, *args):
        subprocess.check_call(["git", *args], cwd=self.root, env=self.env)

    def cli(self, *args, code=0):
        result = subprocess.run([sys.executable, "tools/pre_pr_check.py", *args],
                                cwd=self.root, env=self.env, text=True, capture_output=True)
        self.assertEqual(result.returncode, code, result.stdout + result.stderr)
        return result.stdout

    def plan(self, *args):
        return [item["command"][1:] for item in
                json.loads(self.cli("--list", "--json", *args))["checks"]]

    def test_quick_and_full(self):
        self.assertEqual({cmd[0] for cmd in self.plan()}, {
            "tools/check_dco.py", "tools/check_commit_hygiene.py",
            "tools/tests/test_github_guardrails.py", "tools/check_protected_paths.py",
            "tools/check_3_0_boundaries.py", "tools/build.py", "tools/product_coverage.py",
            "tools/generate_3_0_config.py", "tools/check_firmware_layout.py",
            "tools/check_licenses.py"})
        self.assertIn(["tools/check.sh"], self.plan("--full"))
        self.assertIn(["tools/run_3_0_host_tests.py"], self.plan("--full"))

    def test_paths(self):
        for layer in ("net", "app", "common", "core", "port"):
            directory = self.root / layer
            directory.mkdir()
            (directory / "file").touch()
            self.git("add", ".")
            self.git("commit", "-qm", layer)
            commands = self.plan("--base", "HEAD^")
            self.assertIn(["tools/run_3_0_host_tests.py", "-R", "^" + layer + "_"], commands)
            self.assertEqual(["tools/check_port_contract.py", "--report"] in commands,
                             layer == "port")

    def test_component_names(self):
        directory = self.root / "app/tests"
        directory.mkdir(parents=True)
        (directory / "CMakeLists.txt").write_text("xiaotai_host_test(touch_ui SOURCES ui.c)")
        self.git("add", ".")
        self.git("commit", "-qm", "ui")
        pattern = self.plan()[-1][-1]
        self.assertRegex("touch_ui", pattern)
        self.assertNotRegex("port_touch_ui", pattern)

    def test_base_and_dirty(self):
        (self.root / "extra").touch()
        output = self.cli("--list", "--base", "HEAD")
        self.assertIn("目标分支", output)
        self.assertIn("未提交", output)
        self.assertIn("--base HEAD --head HEAD", output)
        self.cli("--base", "nonexistent", code=2)

    def test_failure_and_skip(self):
        for cmd in self.plan():
            path = self.root / cmd[0]
            path.parent.mkdir(exist_ok=True)
            path.touch()
        (self.tools / "check_dco.py").write_text("raise SystemExit(7)")
        (self.tools / "check_protected_paths.py").write_text("print('受保护路径改动')")
        # Expose Git alone, independently of the developer's compiler setup.
        git = Path(shutil.which("git"))
        (self.root / git.name).symlink_to(git)
        self.env["PATH"] = str(self.root)
        result = json.loads(self.cli("--json", code=7))
        self.assertEqual(result["summary"]["FAIL"], 1)
        self.assertGreater(result["summary"]["SKIP"], 0)
        self.assertIn("ubuntu:24.04", result["docker"])
        self.assertIn("interface-change", str(result["warnings"]))

    def test_hook(self):
        hook = self.root / ".git/hooks/pre-push"
        for _ in range(2):
            self.cli("--install-hook")
        self.assertEqual(hook.read_text().count("tools/pre_pr_check.py"), 1)
        self.assertIn("--no-verify", hook.read_text())
        for _ in range(2):
            self.cli("--uninstall-hook")
        self.assertFalse(hook.exists())
        hook.write_bytes(b"custom")
        for action in ("--install-hook", "--uninstall-hook"):
            self.cli(action, code=1)
            self.assertEqual(hook.read_bytes(), b"custom")


if __name__ == "__main__":
    unittest.main()
