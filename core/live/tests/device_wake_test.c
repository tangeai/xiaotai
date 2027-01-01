// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "live_watch.h"
#include "view_model_fixture.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static live_state_t state;
live_variant_t g_live_variant;
static bool held, closing, locked;
static unsigned wakes, kicks;
static bool error;
static live_sess_rt_t session;
live_sess_rt_t *live_sess_rt(void) { return &session; }
bool live_lock_try_acquire(void) { live_lock_acquire(); return true; }
xiaotai_err_t xiaotai_run(void (*fn)(void *), void *ctx)
{
    CHECK(fn && !ctx);
    ++kicks;
    return XIAOTAI_OK;
}
static int64_t now = 1000000;
static uint64_t gen, hits;
static xiaotai_timer_fn_t tick;

live_state_t *live_state_ptr(void) { return &state; }
void live_lock_acquire(void) { CHECK(!locked); locked = true; }
void live_lock_release(void) { CHECK(locked); locked = false; }
bool live_sess_system_busy_locked(void) { return state.system_action != SYS_IDLE; }
int64_t xiaotai_time_us(void) { return now; }
xiaotai_err_t xiaotai_timer_start(uint32_t ms, xiaotai_timer_fn_t fn, void *ctx, uint32_t *id)
{
    CHECK(ms && fn && !ctx);
    *id = 1;
    tick = fn;
    return XIAOTAI_OK;
}
bool live_sess_enter_operation(void) { CHECK(!locked); ++session.view_depth; return true; }
void live_sess_leave_operation(void) { CHECK(!locked && session.view_depth); --session.view_depth; }
void live_sess_start_ai_owner(void) { CHECK(!held && !locked); ++wakes; }
bool live_watch_owned_locked(void) { return held; }
void live_watch_relinquish_owner(void) { closing = held; }
void live_watch_tick_owner(const live_watch_config_t *cfg, live_watch_status_t *s)
{
    CHECK(!locked && !cfg->camera && !cfg->samples);
    if (closing) {
        held = closing = false;
        return;
    }
    if (!cfg->threshold) {
        CHECK(!held);
        return;
    }
    CHECK(cfg->threshold == 850000);
    if (!held) {
        ++gen;
        hits = 0;
    }
    held = true;
    s->gen = s->local.generation = gen;
    s->config = *cfg;
    s->local.detections = hits;
    if (error) s->error = XIAOTAI_FAIL;
}

#define BLOCK(field, value) do { \
    tick(NULL); CHECK(held && !closing); \
    const uint64_t saved = (field); (field) = (value); \
    ++hits; tick(NULL); CHECK(!held && !wakes); \
    (field) = saved; tick(NULL); CHECK(held && !closing && !wakes); \
    ++hits; tick(NULL); CHECK(closing); \
    (field) = (value); \
    tick(NULL); tick(NULL); CHECK(!held && !wakes); \
    (field) = saved; tick(NULL); CHECK(held && !closing && !wakes); \
} while (0)

int main(void)
{
    state.registered = state.business_installed = state.has_cloud_ops = true;
    state.cloud_session = (xiaotai_cloud_service_session *)(void *)&state;
    state.net_connected = state.cloud_online = true;
    g_live_variant.login = state.online_gen = 7;
    g_live_variant.account_epoch = 2;
    s_view.snap.online = 1;
    s_view.snap.binding.state = XIAOTAI_UI_BOUND;
    s_view.snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_START;
    s_view.settings_view.voice_wake = s_view.settings_view.mic_enabled = 1;
    s_view.settings_view.supported_mask = 1U << XIAOTAI_UI_SETTING_VOICE_WAKE;
    CHECK(!live_wake_start_locked() && tick);
    for (unsigned i = XIAOTAI_UI_CALL_RINGING; i <= XIAOTAI_UI_CALL_TALKING; ++i)
        BLOCK(s_view.snap.call.state, i);
    BLOCK(s_view.snap.room.state, XIAOTAI_UI_SESSION_ACTIVE);
    BLOCK(s_view.snap.ai.state, XIAOTAI_UI_SESSION_ACTIVE);
    BLOCK(s_view.snap.view.state, XIAOTAI_UI_SESSION_CONNECTING);
    BLOCK(s_view.settings_view.mic_enabled, 0);
    BLOCK(s_view.snap.mic_muted, 1);
    BLOCK(s_view.snap.muted, 1);
    BLOCK(s_view.settings_view.voice_wake, 0);
    BLOCK(s_view.settings_view.supported_mask, 0);
    BLOCK(s_view.snap.binding.state, 0);
    BLOCK(s_view.snap.online, 0);
    BLOCK(s_view.snap.actions, 0);
    BLOCK(state.net_connected, false);
    BLOCK(state.cloud_online, false);
    BLOCK(state.online_gen, 0);
    BLOCK(state.q_count, 1);
    BLOCK(state.call.pending_dial.active, true);
    BLOCK(state.draining_rtc_gen, 1);
    BLOCK(state.media_gen, 1);
    BLOCK(state.has_cloud_ops, false);
    BLOCK(state.business_installed, false);
    BLOCK(g_live_variant.account, ACCOUNT_REVOKED);
    BLOCK(g_live_variant.login, 0);
    error = true;
    ++hits;
    tick(NULL);
    CHECK(closing && !wakes);
    error = false;
    tick(NULL);
    tick(NULL);
    CHECK(held && !closing && !wakes);
    ++hits;
    kicks = 0;
    tick(NULL);
    CHECK(kicks == 1);
    now += LIVE_LEASE_HANDOFF_TIMEOUT_US + 1;
    tick(NULL);
    CHECK(!held && !wakes);
    tick(NULL);
    ++hits;
    tick(NULL);
    ++g_live_variant.account_epoch;
    tick(NULL);
    CHECK(!held && !wakes);
    tick(NULL);
    CHECK(held && !closing);
    ++hits;
    tick(NULL);
    CHECK(closing && !wakes);
    tick(NULL);
    CHECK(!held && wakes == 1);
    return 0;
}
