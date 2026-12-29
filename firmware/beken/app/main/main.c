// SPDX-License-Identifier: MIT
/* Shared Beken BK7258 AP startup entry point.
 * Calls chip-neutral xiaotai_app_start() (xiaotai/app_start.h) with a minimal
 * L7 pre-assembly boot hook. Zero legacy platforms/beken/ dependencies, zero
 * UI/business/media orchestration here. */
#include <stddef.h>
#include <components/log.h>
#include <components/system.h>
#include <media_service.h>

#include "bk_private/bk_init.h"
#include "beken_sdk_hooks.h"
#include "xiaotai/app_start.h"
#include "xiaotai_product_config.h"

#define TAG "xiaotai_bk_main"

int main(void)
{
    bk_init();
    BK_LOGI(TAG, "AP boot board=%s product=%s version=%s reset=%u\n",
            XIAOTAI_BOARD_ID, XIAOTAI_PRODUCT_ID, XIAOTAI_FIRMWARE_VERSION,
            (unsigned)bk_misc_get_reset_reason());
    media_service_init();
    const char *url = XIAOTAI_PRODUCT_DISCOVERY_URL;
#ifdef XIAOTAI_DISCOVERY_URL
    if (XIAOTAI_DISCOVERY_URL[0] != '\0') url = XIAOTAI_DISCOVERY_URL;
#endif
    xiaotai_app_start(url, xiaotai_beken_pre_assembly_boot);
    return 0;
}
