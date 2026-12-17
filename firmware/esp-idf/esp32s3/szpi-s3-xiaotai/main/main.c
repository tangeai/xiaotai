// SPDX-License-Identifier: MIT
/* LCKFB ESP32-S3 board, 3.0 basic build: the shared ESP-IDF application
 * (firmware/esp-idf/common/xiaotai_esp_app: the framework with the desk
 * sample, its self-test, the display and key checks, the network engine on
 * the chip's own Wi-Fi with its HTTP and business API checks, the signalling
 * and call checks, the live status screen and the AT field console) with no
 * board hook. No audio and no camera in this build yet. Everything goes to
 * the console. */
#include "sdkconfig.h"
#include "xiaotai/esp_app.h"

void app_main(void)
{
    static const xiaotai_esp_app_board_t board = {
        .discovery_url = CONFIG_XIAOTAI_S3_DISCOVERY_URL,
    };
    xiaotai_esp_app_run(&board);
}
