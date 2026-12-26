// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

/* Private glue for process builds. No credentials, platform paths or
 * device handles are visible to the UI or to the business owner. */
typedef struct {
    const char *url;
    bool offline, probe, portrait;
    int (*foreground)(const void *context, void (*tick)(void));
    const void *context;
    void (*station_close)(void);
} xt_process_t;

int xt_live_process(const xt_process_t *hooks);
xiaotai_err_t xt_live_install_surface(void);
