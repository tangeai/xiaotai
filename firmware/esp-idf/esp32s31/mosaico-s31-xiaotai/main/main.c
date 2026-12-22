// SPDX-License-Identifier: MIT
/* ESP32-S31 Mosaico, 3.0 basic build: opens the board's early TinyUSB CDC
 * console before starting the shared 3.0 live stack with the board boot
 * contract (boot_contract.h: BBPLL restore and 10 s OTA confirmation). */
#include <stdio.h>

#include "sdkconfig.h"
#include "xiaotai/esp_app.h"
#include "xiaotai/port/console.h"
#include "boot_contract.h"

static void boot(void)
{
    const xiaotai_err_t contract = boot_contract_start();
    if (contract != XIAOTAI_OK) printf("boot contract: start 0x%x\n", (unsigned)contract);
}

void app_main(void)
{
    (void)xiaotai_console_open(NULL);
    xiaotai_esp_app_start(CONFIG_XIAOTAI_S31_DISCOVERY_URL, boot);
}
