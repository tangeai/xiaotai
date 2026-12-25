// SPDX-License-Identifier: MIT
#pragma once
/* The board, as a table of plain C functions: the one thing a board author
 * writes for xiaotai/hal.h. The board brings up what its parts share and
 * answers which parts it has; the parts themselves come from the drivers,
 * configured with this board's pins and facts. Everything above reaches them
 * through xiaotai/hal.h, never through this table.
 *
 * Exactly one board in a build defines xiaotai_board_selected(). It returns a
 * table in static storage; no allocation, no work until init(). */
#include <stddef.h>
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    /* Static strings of the board class (board.json "identity"). Available
     * before and regardless of the bring-up, so a failed start can still name
     * its board. */
    xiaotai_board_identity_t identity;

    /* [board] Called once by xiaotai_hal_init(), before any getter. Brings up
     * shared buses, power rails and expanders in the order the hardware needs,
     * and creates the part objects; opens no part. A failure is final for this
     * boot: the getters are then never called. NULL: nothing to bring up. */
    xiaotai_err_t (*init)(void *ctx);

    /* [any] Part by index, NULL past the end. Indexes are dense, and a getter
     * returns the same object for the same index for the whole run. Index 0
     * is the part an engine uses when it needs just one of a kind. A NULL
     * getter: the board has no part of that kind. */
    const xiaotai_audio_input_t *(*audio_input)(void *ctx, size_t index);
    const xiaotai_audio_output_t *(*audio_output)(void *ctx, size_t index);
    const xiaotai_display_t *(*display)(void *ctx, size_t index);
    const xiaotai_input_t *(*input)(void *ctx, size_t index);
    const xiaotai_output_t *(*output)(void *ctx, size_t index);
    const xiaotai_camera_t *(*camera)(void *ctx, size_t index);
    const xiaotai_network_t *(*network)(void *ctx, size_t index);
    const xiaotai_measurement_t *(*measurement)(void *ctx, size_t index);

    /* [any] Hardware diagnostics for xiaotai_hal_report(): forwards to the
     * report functions of the board's chips and parts. Called only after
     * init() succeeded; reads only, never from a real-time task. NULL: no
     * diagnostics. */
    void (*report)(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx);

    /* Passed back unchanged as the first argument of every function in this table. */
    void *ctx;

    /* [any] Optional independent touch part by index (FR-HAL-02); NULL when
     * the board has no standalone touch part or uses legacy display->read_touch. */
    const xiaotai_touch_t *(*touch)(void *ctx, size_t index);
} xiaotai_board_ops_t;

/* Optional getters used by generated tables for system-managed devices.
 * ctx points to a static xiaotai_chip_query_t. The HAL binds only the
 * selected v1 endpoints. Absent or incompatible parts return NULL. */
const xiaotai_audio_input_t *xt_integrated_mic(void *ctx, size_t index);
const xiaotai_audio_output_t *xt_integrated_speaker(void *ctx, size_t index);
const xiaotai_camera_t *xt_integrated_camera(void *ctx, size_t index);
const xiaotai_display_t *xt_hal_panel(void *ctx, size_t index);
const xiaotai_touch_t *xt_integrated_touch(void *ctx, size_t index);

/* The selected board. Defined by exactly one board package of the build. */
const xiaotai_board_ops_t *xiaotai_board_selected(void);

#ifdef __cplusplus
}
#endif
