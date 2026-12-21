"""Exercise the CLI in an isolated repository with stand-in CI commands."""
import json
import os
from pathlib import Path
import re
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

    def test_full_contract(self):
        self.assertIn(["tools/check_port_contract.py", "--report"], self.plan("--full"))

    def test_hal(self):
        (self.root / "hal").mkdir()
        (self.root / "hal/test.c").touch()
        self.git("add", ".")
        self.git("commit", "-qm", "hal")
        self.assertIn(["tools/run_3_0_host_tests.py", "-R", "^hal_"], self.plan())
        self.assertIn(["tools/check_port_contract.py", "--report"], self.plan())

    def test_paths(self):
        for layer in ("net", "app", "common", "core", "port"):
            directory = self.root / layer
            directory.mkdir()
            (directory / "file").touch()
            self.git("add", ".")
            self.git("commit", "-qm", layer)
            commands = self.plan("--base", "HEAD^")
            self.assertIn(["tools/run_3_0_host_tests.py", "-R", "^" + layer + "_"], commands)
            self.assertIn(["tools/check_port_contract.py", "--report"], commands)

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
        self.assertIn("台账", output)
        self.assertIn("origin/3.0", output)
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

    def test_identity_cases(self):
        directory = self.root / "core/identity/tests"
        directory.mkdir(parents=True)
        shutil.copy(SCRIPT.parents[1] / "core/identity/tests/CMakeLists.txt", directory)
        self.git("add", ".")
        self.git("commit", "-qm", "identity")
        pattern = self.plan()[-1][-1]
        for name in ("identity_erase_for_restart", "preferences_setting_store",
                     "preferences_snapshot_deadline_open", "preferences_record_recovery"):
            self.assertRegex(name, pattern)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ctest") and shutil.which("cc"),
                         "requires CMake, CTest and a compiler")
    def test_registered_cases(self):
        sys.path.insert(0, str(SCRIPT.parent))
        self.addCleanup(sys.path.pop, 0)
        import pre_pr_check
        patterns = {layer: pre_pr_check.host_pattern([layer])
                    for layer in ("port", "net", "core", "app", "common", "hal")}
        seen = set()
        for mode in ("ON", "OFF"):
            build = self.root / mode
            subprocess.run(["cmake", "-S", SCRIPT.parents[1] / "tests/host", "-B", build,
                            "-DXIAOTAI_HOST_SANITIZE=" + mode], check=True, stdout=subprocess.PIPE)
            data = json.loads(subprocess.check_output(["ctest", "--show-only=json-v1"], cwd=build))
            for test in data["tests"]:
                cwd = next(p["value"] for p in test["properties"] if p["name"] == "WORKING_DIRECTORY")
                parts = Path(cwd).resolve().relative_to(build.resolve()).parts
                if not parts:
                    continue  # host_all_headers
                layer = parts[1]
                seen.add(layer)
                matched = {key for key, pattern in patterns.items() if re.search(pattern, test["name"])}
                self.assertEqual(matched, {layer}, test["name"])
        self.assertEqual(seen, set(patterns))

    def test_external_hooks(self):
        with tempfile.TemporaryDirectory() as shared:
            self.git("config", "core.hooksPath", shared)
            for action in ("--install-hook", "--uninstall-hook"):
                self.assertIn("core.hooksPath", self.cli(action, code=1))
                self.assertFalse((Path(shared) / "pre-push").exists())

    def test_push_shas(self):
        for cmd in self.plan():
            path = self.root / cmd[0]
            path.parent.mkdir(exist_ok=True)
            path.touch()
        (self.tools / "check_dco.py").write_text(
            "from pathlib import Path\nraise SystemExit(8 if Path('bad').exists() else 0)")
        self.git("add", ".")
        self.git("commit", "-qm", "clean")
        self.git("branch", "clean")
        (self.root / "bad").touch()
        self.git("add", ".")
        self.git("commit", "-qm", "bad")
        self.cli("--install-hook")

        def push(*refs):
            lines = []
            for ref in refs:
                sha = subprocess.check_output(["git", "rev-parse", ref], cwd=self.root,
                                              env=self.env, text=True).strip() if ref else "0" * 40
                lines.append(f"{ref or '(delete)'} {sha} refs/heads/{ref or 'old'} {'1' * 40}\n")
            return subprocess.run(["sh", ".git/hooks/pre-push"], input="".join(lines),
                                  cwd=self.root, env=self.env, capture_output=True, text=True)

        self.assertEqual(push("clean").returncode, 0)
        self.assertEqual(push(None).returncode, 0)
        self.assertNotEqual(push("clean", "HEAD").returncode, 0)
        self.assertTrue((self.root / "bad").exists())

    def test_dependencies(self):
        for cmd in self.plan("--full"):
            path = self.root / cmd[0]
            path.parent.mkdir(exist_ok=True)
            path.touch()
        git = Path(shutil.which("git"))
        (self.root / git.name).symlink_to(git)
        self.env["PATH"] = str(self.root)
        self.env.pop("XIAOTAI_ARM_GCC", None)
        for tool in ("cc", "gcov"):
            path = self.root / tool
            path.write_text("#!/bin/sh\nexit 1\n")
            path.chmod(0o755)
        report = json.loads(self.cli("--full", "--json"))
        skips = {item["name"]: item["reason"] for item in report["checks"] if item["status"] == "SKIP"}
        self.assertIn("bash", skips["check.sh"])
        self.assertIn("cJSON", skips["product_coverage"])
        self.assertIn("arm-none-eabi-gcc", skips["check_port_contract"])
        self.assertIn("ubuntu:24.04", report["docker"])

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
