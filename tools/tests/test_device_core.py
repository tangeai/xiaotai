import os
from pathlib import Path
import shlex
import subprocess
from tempfile import TemporaryDirectory
import unittest

ROOT = Path(__file__).resolve().parents[2]


class DeviceCoreTest(unittest.TestCase):
    def run_host(self, test, *sources):
        with TemporaryDirectory() as directory:
            binary = Path(directory) / test
            subprocess.run([
                *shlex.split(os.environ.get("CC", "cc")), "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-Iproduct/include", *(f"product/src/{source}.c" for source in sources),
                f"product/tests/{test}.c", "-o", str(binary),
            ], cwd=ROOT, check=True)
            subprocess.run([str(binary)], check=True)

    def test_device_call_generations_and_media_admission(self):
        self.run_host("test_device_core", "xiaotai_runtime", "xiaotai_call_state", "xiaotai_device_core")

    def test_binding_store_ack_then_connect(self):
        self.run_host("test_device_binding", "xiaotai_device_binding")


if __name__ == "__main__":
    unittest.main()
