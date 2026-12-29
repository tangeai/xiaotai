# SPDX-License-Identifier: MIT
"""Exercise the actual boot entries up to the handoff to application assembly."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_esp_app_ota_confirm import APP_MAIN, MOCK_HEADERS, ROOT  # noqa: E402
from test_feature_pruning import BOARD, COMPANION, generate  # noqa: E402


STUBS = {
    **MOCK_HEADERS, "sdkconfig.h": "",
    "components/log.h": "#define BK_LOGI(...) ((void)0)\n",
    "components/system.h": "",
    "bk_private/bk_init.h": "static inline void bk_init(void) {}\n",
    "media_service.h": "static inline void media_service_init(void) {}\n",
    "beken_sdk_hooks.h": "static inline void xiaotai_beken_pre_assembly_boot(void) {}\n",
}

BOOT = r"""
#include <stdio.h>
#include "xiaotai/app_start.h"
static void record(const char *url) { puts(url ? url : "<null>"); }
#ifdef TEST_BEKEN
void xiaotai_app_start(const char *url, void (*boot)(void)) { boot(); record(url); }
#elif defined(TEST_LINUX)
#include "launch.h"
#include "foreground.h"
#include "station_gate.h"
static int restore(void) { return 0; }
int xiaotai_port_launch(int argc, char **argv, xiaotai_entry_fn *run)
{
    (void)argc; (void)argv;
    return run(&(xiaotai_entry_options_t){.restore = restore});
}
xiaotai_err_t xt_station_open(const char *a, const char *b, const char *c, const char *d)
{ (void)a; (void)b; (void)c; (void)d; return 0; }
xiaotai_err_t xt_station_offline(void) { return 0; }
void xt_station_close(void) {}
void xt_station_tick(bool online, bool active) { (void)online; (void)active; }
int xt_live_foreground(const void *ctx, void (*tick)(void)) { (void)ctx; (void)tick; return 0; }
int xiaotai_app_run_process(const xiaotai_app_process_t *hooks) { record(hooks->url); return 0; }
#else
#include "esp_ota_ops.h"
#include "xiaotai/port/os.h"
int g_log_info_calls, g_log_warn_calls;
const esp_partition_t *esp_ota_get_running_partition(void) { return NULL; }
esp_err_t esp_ota_get_state_partition(const esp_partition_t *p, esp_ota_img_states_t *s)
{ (void)p; (void)s; return ESP_FAIL; }
esp_err_t esp_ota_mark_app_valid_cancel_rollback(void) { return ESP_FAIL; }
xiaotai_app_ota_health_t xiaotai_app_ota_health(void) { return XIAOTAI_APP_OTA_PENDING; }
xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *c, xiaotai_task_t *t)
{ (void)c; (void)t; return -1; }
void xiaotai_task_exit(void) {}
void xiaotai_delay_ms(uint32_t ms) { (void)ms; }
xiaotai_err_t xiaotai_require_internal_stack(const char *operation) { (void)operation; return 0; }
void xiaotai_esp_app_start(const char *url, void (*boot)(void)) { (void)boot; record(url); }
void app_main(void);
int main(void) { app_main(); return 0; }
#endif
"""


class FirmwareDiscovery(unittest.TestCase):
    def test_entry_precedence(self):
        with tempfile.TemporaryDirectory() as tmp:
            work = Path(tmp)
            for name, contents in STUBS.items():
                path = work / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(contents)
            (work / "boot.c").write_text(BOOT)
            manifest = json.loads(COMPANION.read_text(encoding="utf-8"))
            product = work / manifest["id"] / "product.json"
            product.parent.mkdir()
            entries = (
                ("ESP", APP_MAIN, BOARD),
                ("BEKEN", ROOT / "firmware/beken/app/main/main.c", ROOT / "boards/lckfb/bk7258/board.json"),
                ("LINUX", ROOT / "firmware/linux/app/main.c", ROOT / "boards/luckfox/pico-ultra-w/board.json"),
            )
            includes = [work, ROOT / "common/framework/include", ROOT / "port/include",
                        ROOT / "port/linux", ROOT / "net/linux", ROOT / "app/companion_ui/terminal/launcher"]
            for default in ("https://product.example.test/services", None):
                if default:
                    manifest["branding"]["discovery_url"] = default
                else:
                    del manifest["branding"]["discovery_url"]
                product.write_text(json.dumps(manifest))
                for sdk, entry, board in entries:
                    generated = work / sdk
                    generate(generated, product, board)
                    for override in ("", None, "https://local.example.test/services"):
                        with self.subTest(sdk=sdk, default=default, override=override):
                            flags = [] if override is None else [f'-DXIAOTAI_DISCOVERY_URL="{override}"']
                            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror",
                                            "-fsanitize=address,undefined", f"-DTEST_{sdk}", *flags,
                                            f"-I{generated}", *(f"-I{path}" for path in includes),
                                            entry, work / "boot.c",
                                            "-o", work / "boot"], check=True)
                            actual = subprocess.check_output([work / "boot"], text=True).strip()
                            self.assertEqual(actual, override or default or "<null>")


if __name__ == "__main__":
    unittest.main()
