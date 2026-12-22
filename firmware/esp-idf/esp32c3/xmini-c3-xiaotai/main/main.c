// SPDX-License-Identifier: MIT
/* Xmini-C3 V3 board, 3.0 basic build (T1, no PSRAM): starts the shared 3.0
 * live stack through xiaotai_esp_app_start() with no board boot hook. */
#include <stddef.h>

#include "sdkconfig.h"
#include "xiaotai/esp_app.h"

void app_main(void)
{
    xiaotai_esp_app_start(CONFIG_XIAOTAI_C3_DISCOVERY_URL, NULL);
}
