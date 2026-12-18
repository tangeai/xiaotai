// SPDX-License-Identifier: MIT
/* ESP32-S31 Mosaico, 3.0 basic build: the shared ESP-IDF application
 * (firmware/esp-idf/common/xiaotai_esp_app: the framework with the desk
 * sample, its self-test, the display, audio and key checks, the network engine
 * on the chip's own Wi-Fi with its HTTP and business API checks, the
 * signalling, call and room media checks, the live status screen and the AT
 * field console) with this board's hook: first of all it keeps the boot
 * contract of an application installed by the board's own system
 * (boot_contract.h). No camera. Everything goes to the console. */
#include <stdio.h>

#include "sdkconfig.h"
#include "xiaotai/esp_app.h"
#include "boot_contract.h"
#include "usb_console.h"

static void boot(void)
{
    const xiaotai_err_t contract = boot_contract_start();
    if (contract != XIAOTAI_OK) printf("boot contract: start 0x%x\n", (unsigned)contract);
}

void app_main(void)
{
    const xiaotai_err_t usb = usb_console_start();
    if (usb != XIAOTAI_OK) printf("usb console: start 0x%x\n", (unsigned)usb);
    static const xiaotai_esp_app_board_t board = {
        .discovery_url = CONFIG_XIAOTAI_S31_DISCOVERY_URL,
        .boot = boot,
    };
    xiaotai_esp_app_run(&board);
}
