// SPDX-License-Identifier: MIT
#include <assert.h>
#include "xiaotai/ui_contract.h"

xiaotai_ui_ota_snapshot_t test_ota;
xiaotai_err_t test_ota_err = XIAOTAI_ERR_NOT_SUPPORTED;

xiaotai_err_t xiaotai_ui_ota_snapshot(xiaotai_ui_ota_snapshot_t *out)
{
    assert(out && out->version == XIAOTAI_UI_OTA_SNAPSHOT_VERSION && out->size == sizeof *out);
    if (!test_ota_err) *out = test_ota;
    return test_ota_err;
}
