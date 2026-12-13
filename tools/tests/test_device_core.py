import os
from pathlib import Path
import shlex
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[2]


def _cjson_flags():
    flags = ["-lcjson"]
    if sys.platform == "darwin":
        prefix = Path(subprocess.check_output(["brew", "--prefix", "cjson"], text=True).strip())
        flags = ["-I", str(prefix / "include"), "-I", str(prefix / "include/cjson"), "-L", str(prefix / "lib"), *flags]
    else:
        flags = ["-I/usr/include/cjson", *flags]
    return flags


class DeviceCoreTest(unittest.TestCase):
    def run_host(self, test, *sources, extra_flags=()):
        with TemporaryDirectory() as directory:
            binary = Path(directory) / test
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Iproduct/include", *(f"product/src/{source}.c" for source in sources),
                f"product/tests/{test}.c", *extra_flags, "-o", str(binary),
            ], cwd=ROOT, check=True)
            subprocess.run([str(binary)], check=True)

    def test_device_call_generations_and_media_admission(self):
        self.run_host("test_device_core", "xiaotai_runtime", "xiaotai_call_state", "xiaotai_device_core")

    def test_binding_store_ack_then_connect(self):
        self.run_host("test_device_binding", "xiaotai_device_binding")

    def test_device_ai_lifecycle_drain_and_rejections(self):
        self.run_host(
            "test_device_ai",
            "xiaotai_runtime",
            "xiaotai_ai_protocol",
            "xiaotai_ai_view",
            "xiaotai_contacts",
            "xiaotai_device_ai",
            extra_flags=_cjson_flags(),
        )


if __name__ == "__main__":
    unittest.main()
