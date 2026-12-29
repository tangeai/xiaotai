# SPDX-License-Identifier: MIT
"""Run the shared app_main with IDF stubs, using its real component build flags."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_esp_app_ota_confirm import APP_MAIN, APP_MAIN_CMAKE, MOCK_HEADERS, ROOT  # noqa: E402


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("cmake"), "needs a Linux CMake host")
class EarlyCdcTest(unittest.TestCase):
    def test_console_precedes_app_and_health_check_only_when_enabled(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for name, contents in MOCK_HEADERS.items():
                path = work / name
                path.parent.mkdir(parents=True, exist_ok=True)
                if name == "sdkconfig.h":
                    contents = '#define CONFIG_XIAOTAI_S31_DISCOVERY_URL "test"\n#define CONFIG_XIAOTAI_S3_DISCOVERY_URL "test"\n'
                path.write_text(contents, encoding="ascii")
            (work / "xiaotai/port/console.h").write_text(
                '#include "xiaotai/port/os.h"\nxiaotai_err_t xiaotai_console_open(const void *config);\n',
                encoding="ascii")
            (work / "xiaotai_product_config.h").write_text("#define XIAOTAI_PRODUCT_DISCOVERY_URL NULL\n")
            (work / "generated").mkdir()
            (work / "main").mkdir()
            shutil.copyfile(APP_MAIN_CMAKE, work / "main/CMakeLists.txt")
            (work / "CMakeLists.txt").write_text(PROJECT, encoding="ascii")
            (work / "record.c").write_text(RECORD, encoding="ascii")
            for target, declared, enabled, expected in (
                ("esp32s31", False, False, "AH"), ("esp32s31", False, True, "AH"),
                ("esp32s31", True, False, "AH"), ("esp32s31", True, True, "CAH"),
                ("esp32s3", True, True, "AH"),
            ):
                with self.subTest(target=target, declared=declared, enabled=enabled):
                    out = work / f"build-{target}-{declared}-{enabled}"
                    config = f'set(XIAOTAI_BOARD_TARGET "{target}")\n'
                    if declared:
                        config += "set(XIAOTAI_APP_USB_CDC ON)\n"
                    (work / "generated/xiaotai_3_0.cmake").write_text(config, encoding="ascii")
                    subprocess.run(["cmake", "-S", work, "-B", out, f"-DREPO={ROOT}", f"-DENTRY={APP_MAIN}",
                                    f"-DCONFIG_IDF_TARGET_ESP32S31={int(target == 'esp32s31')}",
                                    f"-DCONFIG_TINYUSB_CDC_ENABLED={int(enabled)}"],
                                   check=True, stdout=subprocess.DEVNULL)
                    subprocess.run(["cmake", "--build", out], check=True, stdout=subprocess.DEVNULL)
                    for failure in (False, True):
                        cmd = [out / "main/boot"] + (["fail"] if failure else [])
                        self.assertEqual(subprocess.check_output(cmd, text=True), expected)


PROJECT = r'''
cmake_minimum_required(VERSION 3.22)
project(cdc_test C)
set(COMPONENT_LIB boot)
function(idf_component_register)
    add_executable(boot "${ENTRY}" "${CMAKE_SOURCE_DIR}/record.c")
    target_include_directories(boot PRIVATE "${CMAKE_SOURCE_DIR}" "${REPO}/common/framework/include")
endfunction()
add_subdirectory(main)
'''

RECORD = r'''
#include <assert.h>
#include <stdio.h>
#include "esp_ota_ops.h"
#include "xiaotai/app_start.h"
#include "xiaotai/port/console.h"
int g_log_info_calls, g_log_warn_calls;
static int fail;
void app_main(void);
xiaotai_err_t xiaotai_console_open(const void *config)
{
    assert(!config);
    putchar('C');
    return fail ? XIAOTAI_ERR_NO_MEM : XIAOTAI_OK;
}
void xiaotai_esp_app_start(const char *url, void (*boot)(void))
{
    assert(url && !boot);
    putchar('A');
}
const esp_partition_t *esp_ota_get_running_partition(void) { putchar('H'); return NULL; }
esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s) { return ESP_FAIL; }
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { assert(0); return ESP_FAIL; }
xiaotai_app_ota_health_t xiaotai_app_ota_health(void) { return XIAOTAI_APP_OTA_PENDING; }
xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *c, xiaotai_task_t *t) { assert(0); return -1; }
void xiaotai_task_exit(void) { assert(0); }
void xiaotai_delay_ms(uint32_t ms) { assert(0); }
xiaotai_err_t xiaotai_require_internal_stack(const char *operation) { return XIAOTAI_OK; }
int main(int argc, char **argv)
{
    fail = argc > 1;
    app_main();
    return 0;
}
'''


if __name__ == "__main__":
    unittest.main()
