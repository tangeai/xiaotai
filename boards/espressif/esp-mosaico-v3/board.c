// SPDX-License-Identifier: MIT
/* ESP-Mosaico (ESP32-S31, core board V1.2) as a 3.0 board table
 * (xiaotai/board_ops.h). This first table names the board and its parts; the
 * part drivers (CO5300 panel, CST9217/CST9220 touch, ES8311 codec, AI key)
 * join it one by one, so until then every part getter is absent and
 * xiaotai_hal_require() reports exactly what is missing. Facts: board.json. */
#include "xiaotai/board_ops.h"

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "board espressif-esp-mosaico-v3 rev 1.2 (ESP32-S31, 16 MB flash, 16 MB PSRAM)");
    write(write_ctx, "parts declared in board.json, not driven yet: display CO5300 480x480, "
          "touch CST9217/CST9220, audio ES8311 16 kHz, 1 key");
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "espressif-esp-mosaico-v3", .revision = "1.2",
                 .profile_model = "ESP-MOSAICO", .profile_chip = "ESP32-S31"},
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
