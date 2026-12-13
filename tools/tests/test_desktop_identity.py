import os
from pathlib import Path
import shlex
import subprocess
import sys
import shutil
from tempfile import TemporaryDirectory
import unittest


ROOT = Path(__file__).resolve().parents[2]


class DesktopIdentityTest(unittest.TestCase):
    def test_json_roundtrip_and_corrupt_records(self):
        crypto = ["-lcrypto"]
        if sys.platform == "darwin":
            prefix = Path(subprocess.check_output(["brew", "--prefix", "openssl@3"], text=True).strip())
            crypto = ["-I", str(prefix / "include"), "-L", str(prefix / "lib"), *crypto]
        json_flags = shlex.split(subprocess.check_output(
            ["pkg-config", "--cflags", "--libs", "libcjson"], text=True
        ))
        with TemporaryDirectory() as directory:
            binary = Path(directory) / "desktop_identity_test"
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Iplatforms/desktop/include", "tools/tests/test_desktop_identity.c",
                "platforms/desktop/src/desktop_thing_identity.c", *crypto, *json_flags, "-o", str(binary),
            ], cwd=ROOT, check=True)
            subprocess.run([str(binary)], cwd=directory, check=True)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--binary":
        with TemporaryDirectory() as working_directory:
            binary = shutil.copy2(sys.argv[2], working_directory)
            sys.exit(subprocess.call([binary], cwd=working_directory))
    unittest.main()
