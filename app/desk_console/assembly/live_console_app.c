// SPDX-License-Identifier: MIT
/* Layer-1 live console application assembly: registers the 5 live business
 * AT commands and wires the shared common/at interactive console engine
 * (xiaotai_engine_at_init / xiaotai_engine_at_start) with graceful degradation
 * if serial console startup fails. Kept under assembly/ so the bare-metal
 * M33 probe of src/ remains independent of the full AT console engine. */
#include "live_commands.h"

#include <stdatomic.h>
#include <stdbool.h>

#include "xiaotai/at.h"
#include "xiaotai/eventlog.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"

#define LIVE_CONSOLE_TAG "live_console"

static atomic_bool s_at_ready;
static atomic_bool s_at_started;
static atomic_bool s_eventlog_owned;
static atomic_int s_at_last_err;

static xiaotai_err_t live_console_app_init(void)
{
    const xiaotai_err_t cmd_err = xiaotai_live_commands_register();
    if (cmd_err != XIAOTAI_OK) {
        return cmd_err;
    }

    if (atomic_load_explicit(&s_at_ready, memory_order_acquire)) {
        return XIAOTAI_OK;
    }

    xiaotai_eventlog_stats_t ev_stats = {0};
    xiaotai_eventlog_stats(&ev_stats);
    bool owned_eventlog = false;
    xiaotai_err_t at_err = XIAOTAI_OK;
    if (ev_stats.capacity == 0U) {
        at_err = xiaotai_eventlog_init(NULL);
        if (at_err == XIAOTAI_OK) {
            owned_eventlog = true;
        }
    }
    if (at_err == XIAOTAI_OK) {
        at_err = xiaotai_engine_at_init();
    }

    if (at_err != XIAOTAI_OK) {
        atomic_store_explicit(&s_at_ready, false, memory_order_release);
        atomic_store_explicit(&s_at_started, false, memory_order_release);
        atomic_store_explicit(&s_eventlog_owned, false, memory_order_release);
        atomic_store_explicit(&s_at_last_err, (int)at_err, memory_order_release);
        XIAOTAI_LOGE(LIVE_CONSOLE_TAG, "interactive console init failed: err=%d; degrading without AT serial",
                     (int)at_err);
        xiaotai_at_reset();
        if (owned_eventlog) {
            xiaotai_eventlog_reset();
        }
        return XIAOTAI_OK;
    }

    if (owned_eventlog) {
        atomic_store_explicit(&s_eventlog_owned, true, memory_order_release);
    }
    atomic_store_explicit(&s_at_last_err, (int)XIAOTAI_OK, memory_order_release);
    atomic_store_explicit(&s_at_ready, true, memory_order_release);
    XIAOTAI_LOGI(LIVE_CONSOLE_TAG, "interactive console initialized (active=%u)", (unsigned)xiaotai_at_active());
    return XIAOTAI_OK;
}

static void live_console_app_start(void)
{
    if (!atomic_load_explicit(&s_at_ready, memory_order_acquire)) {
        XIAOTAI_LOGW(LIVE_CONSOLE_TAG, "interactive console start skipped: degraded (err=%d)",
                     atomic_load_explicit(&s_at_last_err, memory_order_acquire));
        return;
    }
    if (atomic_exchange_explicit(&s_at_started, true, memory_order_acq_rel)) {
        return;
    }
    xiaotai_engine_at_start();
    XIAOTAI_LOGI(LIVE_CONSOLE_TAG, "interactive console started (active=%u)", (unsigned)xiaotai_at_active());
}

void xiaotai_live_console_reset(void)
{
    const bool owned_eventlog = atomic_exchange_explicit(&s_eventlog_owned, false, memory_order_acq_rel);
    atomic_store_explicit(&s_at_ready, false, memory_order_release);
    atomic_store_explicit(&s_at_started, false, memory_order_release);
    atomic_store_explicit(&s_at_last_err, (int)XIAOTAI_OK, memory_order_release);
    xiaotai_at_reset();
    if (owned_eventlog) {
        xiaotai_eventlog_reset();
    }
}

bool xiaotai_live_console_at_ready(xiaotai_err_t *out_err)
{
    if (out_err) {
        *out_err = (xiaotai_err_t)atomic_load_explicit(&s_at_last_err, memory_order_acquire);
    }
    return atomic_load_explicit(&s_at_ready, memory_order_acquire);
}

xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    atomic_store_explicit(&s_at_ready, false, memory_order_release);
    atomic_store_explicit(&s_at_started, false, memory_order_release);
    atomic_store_explicit(&s_at_last_err, (int)XIAOTAI_OK, memory_order_release);

    const xiaotai_application_t app = {
        .name = "live_console",
        .init = live_console_app_init,
        .start = live_console_app_start,
    };
    *out = app;
    return XIAOTAI_OK;
}
