# SPDX-License-Identifier: MIT
"""Check Darwin's test link adapter against the GNU --wrap contract."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


class HostLinkWrap(unittest.TestCase):
    def test_archive_references_and_real_call(self):
        adapter = Path(__file__).resolve().parents[2] / "tests/host/support/darwin_link.py"
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            def run(*args):
                subprocess.run(args, cwd=root, check=True)

            (root / "real.c").write_text(
                "int value(void) { return 4; }\n"
                "int local_call(void) { return value(); }\n")
            (root / "caller.c").write_text(
                "int value(void); int external_call(void) { return value(); }\n")
            (root / "test.c").write_text(
                "int __real_value(void), value(void), local_call(void), external_call(void);\n"
                "int __wrap_value(void) { return 1 + __real_value(); }\n"
                "int main(void) { return value() != 5 || external_call() != 5 || local_call() != 4; }\n")
            run("cc", "-c", "real.c", "caller.c", "test.c")
            run("ar", "rcs", "libfixture.a", "real.o", "caller.o")
            inputs = [root / "libfixture.a", root / "test.o"]
            before = [path.read_bytes() for path in inputs]
            launcher = [sys.executable, adapter] if sys.platform == "darwin" else []
            run(*launcher, "cc", "-Xlinker", "--wrap=value", "test.o", "libfixture.a", "-o", "test")
            run("./test")
            self.assertEqual(before, [path.read_bytes() for path in inputs])


if __name__ == "__main__":
    unittest.main()
