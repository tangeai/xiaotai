"""Exercise SDK patch validation on a disposable, mixed-EOL vendor checkout."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class PatchTest(unittest.TestCase):
    def git(self, *args):
        return subprocess.check_output(["git", "-C", str(self.sdk), *args])

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.sdk = Path(temp.name) / "sdk"
        self.sdk.mkdir()
        self.git("init", "-q")
        self.git("config", "core.autocrlf", "false")
        self.patches = self.sdk.parent / "patches"
        self.patches.mkdir()
        self.tools = self.sdk.parent / "tools"
        self.tools.mkdir()
        for script in (ROOT / "third_party/tools").glob("*byle*.py"):
            shutil.copy(script, self.tools)
        self.pin = self.sdk.parent / "byle-sdk.pin"
        self.orig = b"first  \n" + b"anchor\n" * 10 + b"old\n"
        for name in ("a", "b"):
            (self.sdk / name).write_bytes(self.orig)
        self.git("add", "a", "b")
        self.git("-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                 "commit", "-qm", "vendor")
        self.pin.write_bytes(b"commit = " + self.git("rev-parse", "HEAD"))
        for name in ("a", "b"):
            path = self.sdk / name
            path.write_bytes(self.orig.replace(b"old", b"new"))
            header = self.git("diff", "--full-index", "--", name).split(b"@@", 1)[0]
            (self.patches / (name + ".patch.in")).write_bytes(
                header + b"@@ -12,1 +12,1 @@\n+new\n")
            path.write_bytes(self.orig.replace(b"\n", b"\r\n") if name == "b" else self.orig)
        (self.patches / "series").write_bytes(b"a.patch.in\nb.patch.in\n")

    def invoke(self, *args, check=False, ok=True):
        script = ("check" if check else "apply") + "_byle_patches.py"
        p = subprocess.run([sys.executable, "-B", str(self.tools / script),
                            "--sdk", str(self.sdk), *args], capture_output=True)
        self.assertEqual(p.returncode == 0, ok, p.stderr + p.stdout)

    def test_idempotent_and_exact(self):
        self.invoke("--check")
        self.assertEqual((self.sdk / "b").read_bytes(), self.orig.replace(b"\n", b"\r\n"))
        self.invoke(check=True, ok=False)
        self.invoke()
        self.invoke()
        self.invoke(check=True)
        self.assertFalse(self.git("diff", "--cached"))
        (self.sdk / "a").write_bytes(self.orig)
        self.invoke()
        (self.sdk / "b").write_bytes(self.orig.replace(b"old", b"new").replace(b"first", b"drift"))
        self.invoke(check=True, ok=False)
        self.invoke(ok=False)

    def test_conflict_precedes_writes(self):
        (self.sdk / "b").write_bytes(b"local edit\n")
        self.invoke(ok=False)
        self.assertEqual((self.sdk / "a").read_bytes(), self.orig)

    def test_damaged_patch_fails_before_any_writes(self):
        patch = self.patches / "b.patch.in"
        patch.write_bytes(patch.read_bytes().replace(b"+new", b"+bad"))
        self.invoke("--check", ok=False)
        self.invoke(ok=False)
        self.assertEqual((self.sdk / "a").read_bytes(), self.orig)

    def test_published_templates_omit_vendor_text(self):
        folder = ROOT / "third_party/patches"
        names = (folder / "series").read_text().splitlines()
        self.assertEqual(len(names), 9)
        self.assertFalse(list(folder.glob("*.patch")))
        for name in names:
            self.assertTrue(name.endswith(".patch.in"), name)
            for line in (folder / name).read_bytes().splitlines():
                self.assertTrue(line.startswith((b"diff --git ", b"index ", b"--- a/",
                                                 b"@@ ", b"+", b"@copy ")), name)
                if line.startswith(b"@@ "):
                    self.assertTrue(line.endswith(b"@@"))
        packaging = (folder / names[6]).read_bytes()
        self.assertIn(b"@copy 2:2", packaging)
        kws = (folder / names[1]).read_bytes()
        self.assertIn(b"@copy ", kws)
        self.assertNotIn(b"task_kill(", kws)

    def test_copy_uses_pinned_source_and_invalid_ranges_are_atomic(self):
        path = self.patches / "b.patch.in"
        original = path.read_bytes()
        path.write_bytes(original.replace(b"+new", b"@copy 2:99"))
        self.invoke(ok=False)
        self.assertEqual((self.sdk / "a").read_bytes(), self.orig)
        path.write_bytes(original.replace(b"+new", b"@copy 2:2"))
        self.invoke(ok=False)  # correct count, wrong target hash
        self.assertEqual((self.sdk / "a").read_bytes(), self.orig)
        self.assertFalse(self.git("diff", "--cached"))

    def test_copy_from_same_file_and_boundary_edits(self):
        path = self.patches / "a.patch.in"
        # Reproduce the exact target via insertion, copy, and removal.
        path.write_bytes(path.read_bytes().split(b"@@", 1)[0]
                         + b"@@ -0,0 +1,1 @@\n@copy 1:1 0 keep-trailing\n"
                         + b"@@ -1,1 +1,0 @@\n"
                         + b"@@ -12,1 +12,1 @@\n+new\n")
        self.invoke()
        self.invoke(check=True)
        self.assertEqual((self.sdk / "a").read_bytes(), self.orig.replace(b"old", b"new"))

    def test_wrong_pin(self):
        self.invoke()
        self.pin.write_bytes(b"commit = " + b"0" * 40 + b"\n")
        self.invoke(check=True, ok=False)
        self.invoke(ok=False)


if __name__ == "__main__":
    unittest.main()
