// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/err.h"
#include <stdbool.h>

/* Startup, tick and shutdown run serially on the assembly thread. */
xiaotai_err_t xt_station_open(const char *mac, const char *interface, const char *state, const char *run);
/* No station worker, Wi-Fi credentials or physical network access. */
xiaotai_err_t xt_station_offline(void);
void xt_station_tick(bool online, bool active);
void xt_station_close(void);

/* The native station holds a configuration slot until the worker
 * publishes its result or the command has been cancelled at shutdown. */
xiaotai_err_t xt_station_change_begin(void);
void xt_station_change_end(void);
