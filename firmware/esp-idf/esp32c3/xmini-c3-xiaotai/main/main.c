// SPDX-License-Identifier: MIT
/* Xmini-C3 V3 board, 3.0 basic build (T1, no PSRAM): the shared ESP-IDF
 * application (firmware/esp-idf/common/xiaotai_esp_app: the framework with the
 * desk sample, its self-test, the display, audio and key checks, the call and
 * room media checks, the network engine on the chip's own Wi-Fi with its HTTP
 * and business API checks, the signalling checks, the live status screen in
 * its compact layout on the 128 x 64 OLED and the AT field console) with no
 * board hook: no camera, no video. Everything goes to the console. */
#include "sdkconfig.h"
#include "xiaotai/esp_app.h"

void app_main(void)
{
    static const xiaotai_esp_app_board_t board = {
        .discovery_url = CONFIG_XIAOTAI_C3_DISCOVERY_URL,
    };
    xiaotai_esp_app_run(&board);
}
