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
        driver = ROOT / "hal/drivers/hosted/esp-idf/coprocessor_hosted.c"
        self.assertTrue(driver.is_file())
        cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
        compiler = [cc] if cc else [sys.executable, "-m", "ziglang", "cc"]
        for label, extra_defs, expected_proto in (
            ("with_macro", ['-DXIAOTAI_COPROCESSOR_PROTOCOL_VERSION="3.0.7"'], "3.0.7"),
            ("fallback", [], "unspecified"),
        ):
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                work = Path(tmp)
                inc = work / "stubs"
                inc.mkdir()
                (inc / "eh_host_core.h").write_text(
                    "int eh_host_wait_auto_init_ready(unsigned timeout_ms);\n",
                    encoding="ascii",
                )
                (inc / "eh_host_mcu_transport_init_event.h").write_text(
                    "#include <stdint.h>\nuint16_t eh_host_mcu_transport_get_chip_id(void);\n",
                    encoding="ascii",
                )
                (inc / "eh_host_sys.h").write_text(
                    "#include <stdint.h>\n"
                    "typedef struct { uint32_t major1, minor1, patch1; } eh_host_coprocessor_fwver_t;\n"
                    "typedef struct { char project_name[32]; char version[32]; char idf_ver[32]; "
                    "uint8_t app_elf_sha256[32]; } esp_hosted_app_desc_t;\n"
                    "int eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *out);\n"
                    "int eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *out);\n",
                    encoding="ascii",
                )
                harness = work / "harness.c"
                harness.write_text(
                    '#include <assert.h>\n'
                    '#include <stdio.h>\n'
                    '#include <string.h>\n'
                    '#include "xiaotai/port/log.h"\n'
                    '#include "eh_host_sys.h"\n'
                    '#include "xiaotai/drivers/coprocessor_hosted.h"\n'
                    'static unsigned warnings;\n'
                    'bool xiaotai_log_enabled(uint8_t level, const char *tag) {\n'
                    '    assert(level == XIAOTAI_LOG_LEVEL_WARN && !strcmp(tag, "xiaotai_hosted"));\n'
                    '    ++warnings; return true;\n'
                    '}\n'
                    'static char g_report[512];\n'
                    'static int g_fw_err = XIAOTAI_ERR_TIMEOUT, g_app_err = XIAOTAI_ERR_NO_MEM;\n'
                    'int64_t xiaotai_time_us(void) { return 1000; }\n'
                    'int eh_host_wait_auto_init_ready(unsigned timeout_ms) { (void)timeout_ms; return 0; }\n'
                    'uint16_t eh_host_mcu_transport_get_chip_id(void) { return 0x0du; }\n'
                    'int eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *out) {\n'
                    '    if (g_fw_err != XIAOTAI_OK) return g_fw_err;\n'
                    '    out->major1 = 2; out->minor1 = 13; out->patch1 = 1; return XIAOTAI_OK;\n'
                    '}\n'
                    'int eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *out) {\n'
                    '    memset(out, 0, sizeof(*out)); return g_app_err;\n'
                    '}\n'
                    'static void capture(void *ctx, const char *line) {\n'
                    '    (void)ctx; snprintf(g_report, sizeof(g_report), "%s", line);\n'
                    '}\n'
                    'int main(void) {\n'
                    '    const xiaotai_coprocessor_hosted_config_t cfg = { .link_timeout_ms = 100 };\n'
                    '    const xiaotai_network_t *net = NULL;\n'
                    '    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_OK);\n'
                    '    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_FAIL);\n'
                    '    g_fw_err = XIAOTAI_OK;\n'
                    '    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_FAIL);\n'
                    '    g_app_err = XIAOTAI_OK;\n'
                    '    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_ERR_NOT_FOUND);\n'
                    '    assert(warnings == 3);\n'
                    '    xiaotai_coprocessor_hosted_report(net, capture, NULL);\n'
                    f'    assert(strstr(g_report, "{expected_proto}") != NULL);\n'
                    '    return 0;\n'
                    '}\n',
                    encoding="ascii",
                )
                exe = work / f"hosted_diag_{label}"
                subprocess.run(
                    [
                        *compiler, "-std=c11", "-Wall", "-Wextra", "-Werror",
                        *extra_defs,
                        f"-I{inc}", "-Ihal/include", "-Ihal/drivers/hosted/include", "-Iport/include", "-Iport/host/include",
                        str(driver), str(harness), "-o", str(exe),
                    ],
                    cwd=ROOT, check=True,
                )
                run = subprocess.run([str(exe)], cwd=ROOT, check=True, capture_output=True, text=True)
                lines = run.stderr.splitlines()
                self.assertEqual(len(lines), 3)
                self.assertIn("err=0x107", lines[0])
                self.assertIn("err=0x101, got protocol 2.13.1", lines[1])
                self.assertIn("empty coprocessor app desc", lines[2])
                for line in lines:
                    self.assertIn(f"expected protocol {expected_proto}", line)


if __name__ == "__main__":
    unittest.main()
