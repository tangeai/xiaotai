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
                (inc / "esp_err.h").write_text(
                    "typedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_FAIL (-1)\n",
                    encoding="ascii",
                )
                (inc / "esp_log.h").write_text(
                    "#include <stdio.h>\n"
                    "#define ESP_LOG_WARN 2\n"
                    "extern char g_last_log[512];\n"
                    "static inline void esp_log_level_set(const char *t, int l) { (void)t; (void)l; }\n"
                    "#define ESP_LOGW(tag, fmt, ...) snprintf(g_last_log, sizeof(g_last_log), fmt, ##__VA_ARGS__)\n",
                    encoding="ascii",
                )
                (inc / "eh_host_core.h").write_text(
                    "int eh_host_wait_auto_init_ready(unsigned timeout_ms);\n",
                    encoding="ascii",
                )
                (inc / "eh_host_mcu_transport_init_event.h").write_text(
                    "#include <stdint.h>\nuint16_t eh_host_mcu_transport_get_chip_id(void);\n",
                    encoding="ascii",
                )
                (inc / "eh_host_sys.h").write_text(
                    "#include <stdint.h>\n#include \"esp_err.h\"\n"
                    "typedef struct { uint32_t major1, minor1, patch1; } eh_host_coprocessor_fwver_t;\n"
                    "typedef struct { char project_name[32]; char version[32]; char idf_ver[32]; "
                    "uint8_t app_elf_sha256[32]; } esp_hosted_app_desc_t;\n"
                    "esp_err_t eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *out);\n"
                    "esp_err_t eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *out);\n",
                    encoding="ascii",
                )
                harness = work / "harness.c"
                harness.write_text(
                    '#include <assert.h>\n'
                    '#include <stdio.h>\n'
                    '#include <string.h>\n'
                    '#include "esp_err.h"\n'
                    '#include "eh_host_sys.h"\n'
                    '#include "xiaotai/drivers/coprocessor_hosted.h"\n'
                    'char g_last_log[512];\n'
                    'static char g_report[512];\n'
                    'static int g_fw_err = ESP_FAIL;\n'
                    'int64_t xiaotai_time_us(void) { return 1000; }\n'
                    'int eh_host_wait_auto_init_ready(unsigned timeout_ms) { (void)timeout_ms; return 0; }\n'
                    'uint16_t eh_host_mcu_transport_get_chip_id(void) { return 0x0du; }\n'
                    'esp_err_t eh_host_sys_get_cp_fw_version(eh_host_coprocessor_fwver_t *out) {\n'
                    '    if (g_fw_err != ESP_OK) return g_fw_err;\n'
                    '    out->major1 = 2; out->minor1 = 13; out->patch1 = 1; return ESP_OK;\n'
                    '}\n'
                    'esp_err_t eh_host_sys_get_cp_app_desc(esp_hosted_app_desc_t *out) {\n'
                    '    (void)out; return ESP_FAIL;\n'
                    '}\n'
                    'static void capture(void *ctx, const char *line) {\n'
                    '    (void)ctx; snprintf(g_report, sizeof(g_report), "%s", line);\n'
                    '}\n'
                    'int main(void) {\n'
                    '    const xiaotai_coprocessor_hosted_config_t cfg = { .link_timeout_ms = 100 };\n'
                    '    const xiaotai_network_t *net = NULL;\n'
                    '    assert(xiaotai_coprocessor_hosted_create(&cfg, &net) == XIAOTAI_OK);\n'
                    '    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_FAIL);\n'
                    f'    assert(strstr(g_last_log, "{expected_proto}") != NULL);\n'
                    '    g_fw_err = ESP_OK;\n'
                    '    g_last_log[0] = 0;\n'
                    '    assert(net->prepare(net->self, false, NULL, NULL) == XIAOTAI_FAIL);\n'
                    f'    assert(strstr(g_last_log, "{expected_proto}") != NULL);\n'
                    '    assert(strstr(g_last_log, "2.13.1") != NULL);\n'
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
                        f"-I{inc}", "-Ihal/include", "-Ihal/drivers/hosted/include", "-Iport/include",
                        str(driver), str(harness), "-o", str(exe),
                    ],
                    cwd=ROOT, check=True,
                )
                subprocess.run([str(exe)], cwd=ROOT, check=True)


if __name__ == "__main__":
    unittest.main()
