"""Verify 43C Hosted coprocessor contract propagates into generated header, CMake and driver diagnostics."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import generate_3_0_config as gen  # noqa: E402


class LinkDiagnostics(unittest.TestCase):
    def test_43c_coprocessor_contract_is_generated(self):
        self.assertFalse((ROOT / "firmware/esp-idf/esp32p4/waveshare-touch-lcd-43c").exists())
        board = ROOT / "boards/waveshare/esp32p4-touch-lcd-43c/board.json"
        product = ROOT / "products/companion/product.json"
        files = gen.render(ROOT, board, product)
        header = files[gen.HEADER_NAME].decode("ascii")
        cmake = files[gen.CMAKE_NAME].decode("ascii")
        hosted = files["xiaotai_hosted.defaults"].decode("ascii")
        for token in (
            'XIAOTAI_COPROCESSOR_KEY',
            '"c6"',
            'XIAOTAI_COPROCESSOR_TARGET',
            '"esp32c6"',
            'XIAOTAI_COPROCESSOR_STACK',
            '"esp-hosted"',
            'XIAOTAI_COPROCESSOR_PROTOCOL_VERSION',
            '"3.0.7"',
            'XIAOTAI_COPROCESSOR_APP_PROJECT',
            '"eh_cp_wifi_sta"',
            'XIAOTAI_COPROCESSOR_PROVISIONING',
            '"factory-updater"',
        ):
            self.assertIn(token, header)
        for line in (
            'set(XIAOTAI_COPROCESSOR_KEY "c6")',
            'set(XIAOTAI_COPROCESSOR_TARGET "esp32c6")',
            'set(XIAOTAI_COPROCESSOR_STACK "esp-hosted")',
            'set(XIAOTAI_COPROCESSOR_PROTOCOL_VERSION "3.0.7")',
            'set(XIAOTAI_COPROCESSOR_APP_PROJECT "eh_cp_wifi_sta")',
            'set(XIAOTAI_COPROCESSOR_PROVISIONING "factory-updater")',
        ):
            self.assertIn(line, cmake)
        self.assertIn("CONFIG_ESP_HOSTED_CP_TARGET_ESP32C6=y\n", hosted)

    def test_coprocessor_hosted_driver_logs_expected_protocol_with_and_without_macro(self):
        driver = ROOT / "hal/adapters/coprocessor_hosted.c"
        self.assertTrue(driver.is_file())
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
        for label, extra_defs, expected_proto in (
            ("with_macro", ['-DXIAOTAI_COPROCESSOR_PROTOCOL_VERSION="3.0.7"'], "3.0.7"),
            ("fallback", [], "unspecified"),
        ):
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                work = Path(tmp)
                harness = ROOT / "hal/tests/coprocessor_diagnostics.c"
                exe = work / f"hosted_diag_{label}"
                subprocess.run(
                    [
                        *compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *extra_defs,
                        "-Ihal/include", "-Ihal/drivers/hosted/include", "-Iport/include", "-Iport/host/include",
                        str(driver), str(harness), "-o", str(exe),
                    ],
                    cwd=ROOT, check=True,
                )
                run = subprocess.run([str(exe)], cwd=ROOT, check=True, capture_output=True, text=True)
                missing, success = run.stdout.splitlines()
                self.assertIn(f"expected protocol {expected_proto}", missing)
                self.assertIn("no identity", missing)
                self.assertIn("chip 0x1234000d", success)
                self.assertIn("eh_cp_wifi_sta v1.4", success)
                self.assertIn("sdk sdk6", success)
                self.assertIn("protocol 2.13.1", success)
                self.assertIn("elf abababababababab", success)
                lines = run.stderr.splitlines()
                self.assertEqual(len(lines), 3)
                self.assertIn("err=0x107", lines[0])
                self.assertIn("err=0xffffffff", lines[1])
                self.assertIn("err=0x105", lines[2])
                for line in lines:
                    self.assertIn(f"expected protocol {expected_proto}", line)


if __name__ == "__main__":
    unittest.main()
