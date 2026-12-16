// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (chip revision 3.x) as a 3.0 board
 * table (xiaotai/board_ops.h). This first table names the board and its parts;
 * the part drivers (ST7796 panel, FT5x06 touch, ES8311 codec, OV5647 camera,
 * ESP32-C6 Wi-Fi coprocessor, main key) join it one by one, so until then every
 * part getter is absent and xiaotai_hal_require() reports exactly what is
 * missing. Facts: board.json. */
#include "xiaotai/board_ops.h"

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "board waveshare-p4-rev3-v3 rev3 (ESP32-P4, 16 MB flash, 32 MB PSRAM)");
    write(write_ctx, "parts declared in board.json, not driven yet: display ST7796 480x320, touch FT5x06, "
          "audio ES8311 16 kHz, camera OV5647, Wi-Fi via ESP32-C6, 1 key");
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "waveshare-p4-rev3-v3", .revision = "rev3",
                 .profile_model = "ESP32-P4-WIFI6-Touch-LCD-3.5", .profile_chip = "ESP32-P4"},
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
