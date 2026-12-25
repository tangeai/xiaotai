// SPDX-License-Identifier: MIT
/* Synthetic board. The production table is emitted from the board manifest. */
#include "xiaotai/board_ops.h"
#include "chip_linux.h"
#include "managed_parts.h"

static const xiaotai_network_t *network(void *ctx, size_t index)
{
    (void)ctx;
    static const xiaotai_network_t part = {.desc = {.kind = XIAOTAI_NETWORK_WIFI}};
    return index ? NULL : &part;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static xiaotai_chip_query_t query = xiaotai_chip_query;
    static const xiaotai_board_ops_t board = {
        .ctx = &query,
        .identity = {.model = "host", .revision = "test"},
        .audio_input = xiaotai_managed_mic,
        .audio_output = xiaotai_managed_speaker,
        .camera = xiaotai_managed_camera,
        .display = xiaotai_managed_display,
        .touch = xiaotai_managed_touch,
        .network = network,
    };
    return &board;
}
