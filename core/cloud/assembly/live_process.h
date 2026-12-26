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
    bool (*quit)(void);
    int (*listen)(int (*command)(const char *, int32_t, char *, size_t));
    void (*disconnect)(void);
    void (*station_tick)(bool online, bool active);
    void (*station_close)(void);
} xt_process_t;

int xt_live_process(const xt_process_t *hooks);
xiaotai_err_t xt_live_install_surface(void);
int xt_console_request(const char *, int32_t, char *, size_t);
xiaotai_err_t xt_live_ui_begin(void);
unsigned xt_live_present(void);
bool xt_live_ui_exit_requested(void);
void xt_live_ui_release(void);
