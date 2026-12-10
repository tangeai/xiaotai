"""Exercise the fish tank's first open and subsequent opens at the NVS boundary."""
from pathlib import Path
import tempfile
import unittest

from test_s3_product_regressions import ROOT, function, run_c

SRC = ROOT / "platforms/esp-idf/components/starter_product/src"
PRODUCT = ROOT / "product"


class AquariumSaveUpgrade(unittest.TestCase):
    def test_open_preserves_or_initializes_aquarium_save(self):
        host = (SRC / "starter_script_app.c").read_text()
        saves = (SRC / "starter_script_save.inc").read_text()
        adapter = SRC / "starter_aquarium_save.c"
        with tempfile.TemporaryDirectory() as directory:
            headers = Path(directory)
            (headers / "esp_err.h").write_text(r'''
#pragma once
typedef int esp_err_t;
enum { ESP_OK, ESP_ERR_INVALID_CRC, ESP_ERR_INVALID_STATE, ESP_ERR_TIMEOUT,
       ESP_ERR_NVS_NOT_FOUND, ESP_ERR_NVS_INVALID_LENGTH, ESP_ERR_NVS_TYPE_MISMATCH };
''')
            (headers / "nvs.h").write_text(r'''
#pragma once
#include <stddef.h>
#include "esp_err.h"
typedef int nvs_handle_t;
enum { NVS_READONLY, NVS_READWRITE };
esp_err_t nvs_open(const char *name, int mode, nvs_handle_t *handle);
void nvs_close(nvs_handle_t handle);
esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out, size_t *size);
esp_err_t nvs_find_key(nvs_handle_t handle, const char *key, void *type);
esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *data, size_t size);
esp_err_t nvs_commit(nvs_handle_t handle);
''')
            replay = Path(__file__).with_suffix(".c").read_text()
            calls = "".join([function(host, "save_key"), function(host, "store"),
                             function(saves, "read_app_save"), function(saves, "load_app_save"),
                             function(host, "service_script_saves")])
            run_c(replay.replace("/* PRODUCTION_SAVE_PATH */", calls),
                  include_dirs=[headers, SRC, PRODUCT / "include"],
                  sources=[PRODUCT / "src/xiaotai_aquarium.c", adapter])


if __name__ == "__main__":
    unittest.main()
