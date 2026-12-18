// SPDX-License-Identifier: MIT
#include "sdkconfig.h"
#include "xiaotai/esp_app.h"

void app_main(void)
{
    xiaotai_esp_app_start(CONFIG_XIAOTAI_S3_DISCOVERY_URL, NULL);
}
