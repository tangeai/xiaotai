// SPDX-License-Identifier: MIT
/* Real owner, input lease and serial watch worker. Control only the poll
 * clock, a single queue failure and the physical capture boundary. */
#include "live_session_internal.h"
#include "live_watch.h"
#include "xiaotai/board_ops.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return NULL; }
static xiaotai_signal_t ready, done;
static xiaotai_timer_fn_t poll_fn;
static uint32_t timer;
static atomic_bool drop, race;
static atomic_uint closes, canceled;
static bool fail_timer, busy;

xiaotai_err_t __real_xiaotai_run(void (*fn)(void *), void *);
xiaotai_err_t __wrap_xiaotai_run(void (*fn)(void *), void *ctx)
{
    if (atomic_exchange(&drop, false)) return XIAOTAI_ERR_NO_MEM;
    return __real_xiaotai_run(fn, ctx);
}

xiaotai_err_t __real_xiaotai_timer_start(uint32_t, xiaotai_timer_fn_t, void *, uint32_t *);
xiaotai_err_t __wrap_xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    if (ms != 50 || id != &g_live_variant.wake_timer) return __real_xiaotai_timer_start(ms, fn, ctx, id);
    CHECK(xiaotai_on_owner());
    if (fail_timer) return XIAOTAI_ERR_NO_MEM;
    poll_fn = fn;
    CHECK(!__real_xiaotai_timer_start(60000, fn, ctx, id));
    timer = *id;
    return XIAOTAI_OK;
}

void __real_xiaotai_timer_cancel(uint32_t);
void __wrap_xiaotai_timer_cancel(uint32_t id)
{
    if (id && id == timer && xiaotai_on_owner()) ++canceled;
    __real_xiaotai_timer_cancel(id);
}

xiaotai_media_status_t __wrap_xiaotai_media_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    CHECK(g && cfg->capture && !cfg->transmit && !xiaotai_on_owner());
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t __wrap_xiaotai_media_enable_local(uint64_t g, const xiaotai_media_local_options_t *opts)
{
    CHECK(g && opts->flags == XIAOTAI_MEDIA_LOCAL_SCORES);
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t __wrap_xiaotai_media_start(uint64_t g)
{
    CHECK(g);
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t __wrap_xiaotai_media_stop(uint64_t g, uint32_t ms)
{
    CHECK(g && !ms && !xiaotai_lease_idle());
    if (busy) {
        busy = false;
        return XIAOTAI_MEDIA_BUSY;
    }
    ++closes;
    return XIAOTAI_MEDIA_OK;
}
xiaotai_media_status_t __wrap_xiaotai_media_get_local_status(uint64_t g, xiaotai_media_local_status_t *s)
{
    CHECK(xiaotai_on_owner());
    s->generation = g;
    xiaotai_signal_give(&ready);
    if (race) {
        const int64_t limit = xiaotai_time_us() + 2000000;
        for (;;) {
            live_lock_acquire();
            CHECK(g_sess.view_depth);
            const bool sealed = g_live.ai.io_stopping;
            live_lock_release();
            if (sealed) break;
            CHECK(xiaotai_time_us() < limit);
            xiaotai_delay_ms(1);
        }
    }
    return XIAOTAI_MEDIA_OK;
}

static void fire(void)
{
    __real_xiaotai_timer_cancel(timer);
    poll_fn(NULL);
}

static void begin(void *arg)
{
    (void)arg;
    live_lock_acquire();
    g_live.registered = g_live.business_installed = g_live.has_cloud_ops = true;
    g_live.cloud_session = (void *)&ready;
    g_live.net_connected = g_live.cloud_online = true;
    g_live_variant.login = g_live.online_gen = 7;
    g_live_variant.account_epoch = 2;
    live_view_model_t *v = (live_view_model_t *)live_view_locked();
    v->snap.online = 1;
    v->snap.binding.state = XIAOTAI_UI_BOUND;
    v->snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_START;
    v->settings_view.voice_wake = v->settings_view.mic_enabled = 1;
    v->settings_view.supported_mask = 1U << XIAOTAI_UI_SETTING_VOICE_WAKE;
    CHECK(!live_wake_start_locked());
    live_lock_release();
    fire();
}

static void retire(void *arg)
{
    if (arg) {
        fail_timer = true;
        drop = true;
        fire();
    } else {
        live_lock_acquire();
        g_live_variant.account = ACCOUNT_REVOKED;
        live_lock_release();
        live_sess_revoke_owner();
    }
    xiaotai_signal_give(&done);
}

static void reset_owner(void *ctx)
{
    (void)ctx;
    xiaotai_live_reset();
    xiaotai_signal_give(&done);
}

int main(int argc, char **argv)
{
    busy = argc > 1 && !strcmp(argv[1], "busy");
    race = argc > 1 && !strcmp(argv[1], "race");
    CHECK(!xiaotai_signal_init(&ready) && !xiaotai_signal_init(&done));
    CHECK(!xiaotai_framework_start(&(xiaotai_framework_config_t){0}));
    CHECK(!xiaotai_run(begin, NULL));
    CHECK(xiaotai_signal_take(&ready, 2500) && !xiaotai_lease_idle());
    const bool owner = argc > 1 && !strcmp(argv[1], "owner");
    if (owner) {
        CHECK(!xiaotai_run(reset_owner, NULL));
        CHECK(xiaotai_signal_take(&done, 2500));
    } else if (argc > 1 && !race && !busy) {
        CHECK(!xiaotai_run(retire, !strcmp(argv[1], "timer") ? &done : NULL));
        CHECK(xiaotai_signal_take(&done, 2500));
        CHECK(!xiaotai_live_wait_workers_idle(2500));
        CHECK(xiaotai_lease_idle() && closes == 1);
    }
    if (!owner) xiaotai_live_reset();
    CHECK(!g_live.registered && xiaotai_lease_idle() && closes == 1);
    CHECK(fail_timer || canceled == 1);
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&ready);
    xiaotai_signal_deinit(&done);
    return 0;
}
