from config_store_fixture import config_store_fixture
"""Check the serial EP override at its public command and storage seams."""

import re
import unittest

from test_s3_product_regressions import ROOT, function, run_c


P4_CONFIG = ROOT / "platforms/esp-idf/components/runtime_config/src/runtime_config.c"
P4_CONSOLE = ROOT / "platforms/esp-idf/components/starter_console/src/starter_console.c"
P4_START = ROOT / "platforms/esp-idf/main/app_main.c"
P4_SDK = ROOT / "platforms/esp-idf/components/starter_tirtc/src/starter_tirtc.c"
P4_PLATFORM = ROOT / "platforms/esp-idf/components/platform_client/src/platform_client.c"
S3_CONSOLE_CMAKE = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/components/starter_console/CMakeLists.txt"
S3_CONFIG_CMAKE = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/components/runtime_config/CMakeLists.txt"
S3_MAIN_CMAKE = ROOT / "firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/main/CMakeLists.txt"


class SerialEndpointOverride(unittest.TestCase):
    def test_validator_accepts_path_and_rejects_malformed_urls(self):
        p4 = function(P4_CONFIG.read_text(), "runtime_config_endpoint_valid")
        run_c(f'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#define RUNTIME_TIRTC_ENDPOINT_MAX 256
{p4}
int main(void) {{
    assert(runtime_config_endpoint_valid("http://ep-open.tangeopen.com"));
    assert(runtime_config_endpoint_valid("http://ep-open.tangeopen.com/pre"));
    assert(runtime_config_endpoint_valid("https://ep.example.com:8443"));
    assert(runtime_config_endpoint_valid("https://ep.example.com:8443/pre/v1"));
    assert(!runtime_config_endpoint_valid(""));
    assert(!runtime_config_endpoint_valid("ftp://ep.example.com"));
    assert(!runtime_config_endpoint_valid("http://"));
    assert(!runtime_config_endpoint_valid("http://user@host"));
    assert(!runtime_config_endpoint_valid("http://host/pre?token=x"));
    assert(!runtime_config_endpoint_valid("http://host/pre#fragment"));
    assert(!runtime_config_endpoint_valid("http://host/pre path"));
    assert(!runtime_config_endpoint_valid("http://host:bad"));
    assert(!runtime_config_endpoint_valid("http://host:0"));
    assert(!runtime_config_endpoint_valid("http://host:65536"));
}}
''')

    def test_p4_public_storage_round_trip_and_reset(self):
        source = P4_CONFIG.read_text()
        functions = "\n".join(function(source, name) for name in (
            "runtime_config_endpoint_valid", "runtime_config_load_endpoint",
            "runtime_config_save_endpoint", "runtime_config_clear_endpoint"))
        run_c(config_store_fixture() + r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define RUNTIME_TIRTC_ENDPOINT_MAX 256
#define TIRTC_ENDPOINT_NVS_NAMESPACE "tirtc_ep"
#define TIRTC_ENDPOINT_NVS_KEY "url"
#define NVS_READONLY 1
#define NVS_READWRITE 2
#define ESP_OK 0
#define ESP_ERR_NVS_NOT_FOUND 1
#define ESP_ERR_INVALID_ARG 2
#define ESP_ERR_INVALID_STATE 9
typedef int esp_err_t;
typedef int nvs_handle_t;
static char stored[256];
static int commits;
static esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle) {
    assert(!strcmp(name, "tirtc_ep"));
    if (mode == NVS_READONLY && !stored[0]) return ESP_ERR_NVS_NOT_FOUND;
    *handle = 1; return ESP_OK;
}
static esp_err_t nvs_get_str(nvs_handle_t h, const char *key, char *out, size_t *size) {
    assert(!strcmp(key,"url"));
    if (!stored[0]) return ESP_ERR_NVS_NOT_FOUND;
    if (*size < strlen(stored)+1) return ESP_ERR_INVALID_ARG;
    strcpy(out,stored); return ESP_OK;
}
static esp_err_t nvs_set_str(nvs_handle_t h, const char *key, const char *value) {
    assert(!strcmp(key,"url")); strcpy(stored,value); return ESP_OK;
}
static esp_err_t nvs_erase_key(nvs_handle_t h, const char *key) {
    stored[0]=0; return ESP_OK;
}
static esp_err_t nvs_commit(nvs_handle_t h) { commits++; return ESP_OK; }
static void nvs_close(nvs_handle_t h) {}
''' + functions + r'''
int main(void) {
    char out[256];
    assert(runtime_config_load_endpoint(out,sizeof(out))==ESP_ERR_NVS_NOT_FOUND && !out[0]);
    assert(runtime_config_save_endpoint("http://ep-open.tangeopen.com/pre")==ESP_OK);
    assert(commits==1);
    assert(runtime_config_load_endpoint(out,sizeof(out))==ESP_OK);
    assert(!strcmp(out,"http://ep-open.tangeopen.com/pre"));
    assert(runtime_config_save_endpoint("ftp://bad")==ESP_ERR_INVALID_ARG);
    assert(runtime_config_clear_endpoint()==ESP_OK && commits==2);
    assert(runtime_config_load_endpoint(out,sizeof(out))==ESP_ERR_NVS_NOT_FOUND && !out[0]);
}
''')

    def test_serial_commands_persist_and_reboot(self):
        p4 = P4_CONSOLE.read_text()
        for name in ("ep-show", "ep-set", "ep-reset"):
            self.assertIn(f'register_command("{name}"', p4)
        self.assertNotIn('register_command("ep",', p4)
        self.assertIn("runtime_config_save_endpoint(argv[1])", p4)
        self.assertIn("runtime_config_clear_endpoint()", p4)
        self.assertIn("Platform discovery base:", p4)

    def test_saved_base_forms_services_url(self):
        for path, name in ((P4_CONFIG, "runtime_config_format_discovery_url"),):
            with self.subTest(board=path.name):
                run_c('''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
''' + function(path.read_text(), name) + f'''
int main(void) {{
    char url[256];
    assert({name}("http://ep-open.tangeopen.com/pre", url, sizeof(url)));
    assert(!strcmp(url, "http://ep-open.tangeopen.com/pre/services"));
    assert({name}("http://ep-open.tangeopen.com/pre/", url, sizeof(url)));
    assert(!strcmp(url, "http://ep-open.tangeopen.com/pre/services"));
    assert(!{name}("http://host", url, 8));
}}
''')

    def test_boot_override_selects_discovery_and_tirtc_uses_response(self):
        p4_start = P4_START.read_text()
        self.assertIn("runtime_config_load_endpoint(s_discovery_base", p4_start)
        self.assertIn(".discovery_url = s_discovery_url", p4_start)
        self.assertIn("platform_client_discover_tirtc_endpoint", p4_start)
        self.assertLess(p4_start.index("platform_client_discover_tirtc_endpoint"),
                        p4_start.index("starter_tirtc_start(&tirtc)"))
        self.assertIn(".service_endpoint = s_tirtc_endpoint", p4_start)
        self.assertNotIn(".service_endpoint = endpoint_err", p4_start)
        self.assertIn('"tirtc-srv", s_services.tirtc', P4_PLATFORM.read_text())
        self.assertIn("TIRTC_OPT_SERVICE_ENDPOINT, config->service_endpoint", P4_SDK.read_text())

    def test_lckfb_s3_uses_the_same_console_storage_and_boot_path(self):
        self.assertIn("platforms/esp-idf/components/starter_console/CMakeLists.txt",
                      S3_CONSOLE_CMAKE.read_text())
        self.assertIn("platforms/esp-idf/components/runtime_config/CMakeLists.txt",
                      S3_CONFIG_CMAKE.read_text())
        self.assertIn("platforms/esp-idf/main/CMakeLists.txt", S3_MAIN_CMAKE.read_text())


if __name__ == "__main__":
    unittest.main()
