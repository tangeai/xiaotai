// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/entry.h"
#include <stdint.h>

/* Process lifecycle only. Each module owns its workers. Start is transactional:
 * unwind a partial start locally, complete starts are stopped in reverse order.
 * The context is borrowed until stop. A failed stop prevents teardown of
 * dependencies that may still have outstanding loans. */
typedef struct {
    const xiaotai_entry_options_t *options;
    uint32_t available_needs;
    /* A preference snapshot exchanged only by poll functions on the runtime
     * task. Modules without a display leave it unset. */
    struct { bool valid; uint8_t percent; } backlight;
} xiaotai_runtime_t;
#define XIAOTAI_RUNTIME_DONE UINT32_MAX
struct xiaotai_entry_module {
    int (*start)(xiaotai_runtime_t *);
    unsigned (*poll)(void); /* milliseconds until the next poll, or DONE */
    int (*stop)(void);
    int (*recover)(void);  /* exclusive maintenance mode, no start or poll */
    xiaotai_entry_command_t command;
};
xiaotai_entry_fn xiaotai_runtime_run;
