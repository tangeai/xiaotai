// SPDX-License-Identifier: MIT
#include "sdkconfig.h"
#include "xiaotai/esp_app.h"

void app_main(void)
{
    xiaotai_esp_app_start(XIAOTAI_DISCOVERY_URL, NULL);
}
