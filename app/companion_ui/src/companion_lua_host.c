// SPDX-License-Identifier: MIT
/* [owner]-side Lua UI host bridge, synchronization, and physical key rescue.
 *
 * Compiled and linked ONLY when XIAOTAI_ENABLE_LUA_UI is enabled.
 * Strictly Layer-1: consumes only public app/common/port headers and
 * companion_ui_internal.h. */
#include "companion_lua_host.h"
#include "companion_lua_internal.h"
#include "companion_ui_internal.h"

#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_switch.h"

#define LUA_HOST_TAG "lua_host"
#define LUA_HOST_TEMPLATE_NAME "companion.lua"
#define LUA_HOST_VIEW_ID "lua.active"

static companion_lua_host_t s_host;
static xiaotai_mutex_t s_lock;
static atomic_bool s_lock_ready;

static xiaotai_signal_t s_done_sig;
static atomic_bool s_done_sig_ready;

static atomic_bool s_wanted;
static atomic_bool s_covered;
static atomic_bool s_handles_ring_call;
static atomic_bool s_handles_active_call;
static atomic_bool s_sync_queued;
static atomic_bool s_rescue_pending;
static atomic_uint s_rescue_seq;
static atomic_uint s_load_gen;
static atomic_uint s_seed_seq;

/* [owner]-only raw main-key hold tracker for rescue in IDLE context. */
static bool s_rescue_key_down;
static bool s_rescue_key_fired;
static uint32_t s_rescue_down_ms;

static bool init_primitives_once(void)
{
    if (!atomic_load(&s_lock_ready)) {
        if (xiaotai_mutex_init(&s_lock) == XIAOTAI_OK) atomic_store(&s_lock_ready, true);
    }
    if (!atomic_load(&s_done_sig_ready)) {
        if (xiaotai_signal_init(&s_done_sig) == XIAOTAI_OK) atomic_store(&s_done_sig_ready, true);
    }
    return atomic_load(&s_lock_ready) && atomic_load(&s_done_sig_ready) &&
           companion_lua_saves_init_primitives();
}

companion_lua_host_t *companion_lua_host_state(void) { return &s_host; }

bool companion_lua_host_lock(void)
{
    if (!atomic_load(&s_lock_ready)) return false;
    return xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER);
}

void companion_lua_host_unlock(void) { xiaotai_mutex_unlock(&s_lock); }

void companion_lua_host_notify_done(void)
{
    if (atomic_load(&s_done_sig_ready)) xiaotai_signal_give(&s_done_sig);
}

static void lua_sync_owner_cb(void *ctx)
{
    (void)ctx;
    atomic_store(&s_sync_queued, false);
    if (atomic_load(&s_wanted)) (void)xiaotai_companion_ui_sync();
}

void companion_lua_host_schedule_owner_sync(void)
{
    if (xiaotai_on_owner()) {
        if (atomic_load(&s_wanted)) (void)xiaotai_companion_ui_sync();
        return;
    }
    if (!atomic_exchange(&s_sync_queued, true)) {
        if (xiaotai_run(lua_sync_owner_cb, NULL) != XIAOTAI_OK) {
            atomic_store(&s_sync_queued, false);
        }
    }
}

uint32_t companion_lua_host_next_seed(void)
{
    const uint64_t t = (uint64_t)xiaotai_time_us();
    const uint32_t n = atomic_fetch_add(&s_seed_seq, 1U) + 1U;
    uint32_t x = (uint32_t)(t ^ (t >> 32)) ^ (n * UINT32_C(0x9e3779b9));
    x ^= x >> 16;
    x *= UINT32_C(0x7feb352d);
    x ^= x >> 15;
    x *= UINT32_C(0x846ca68b);
    x ^= x >> 16;
    return x ? x : 1U;
}

bool companion_lua_host_is_wanted(void) { return atomic_load(&s_wanted); }

void companion_lua_host_update_cover_flags(bool covered, bool handles_ring, bool handles_call)
{
    const bool prev_covered = atomic_exchange(&s_covered, covered);
    const bool prev_ring = atomic_exchange(&s_handles_ring_call, handles_ring);
    const bool prev_call = atomic_exchange(&s_handles_active_call, handles_call);
    if ((prev_covered != covered || prev_ring != handles_ring || prev_call != handles_call) &&
        atomic_load(&s_wanted)) {
        companion_lua_host_schedule_owner_sync();
    }
}

void companion_lua_host_clear_cover_flags(void)
{
    atomic_store(&s_covered, false);
    atomic_store(&s_handles_ring_call, false);
    atomic_store(&s_handles_active_call, false);
}

bool companion_lua_host_take_rescue_pending(void)
{
    return atomic_exchange(&s_rescue_pending, false);
}

void companion_lua_host_clear_rescue_pending(void)
{
    atomic_store(&s_rescue_pending, false);
}

uint32_t companion_lua_host_take_rescue_seq(void)
{
    return atomic_exchange(&s_rescue_seq, 0U);
}

/* ------------------------------------------- Internal AT+LUA entrypoints */

void companion_lua_host_get_status(companion_lua_status_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (!companion_lua_host_lock()) return;
    out->mounted = s_host.mounted;
    out->lua_active = s_host.lua_active;
    out->manual_covered = s_host.manual_covered;
    out->last_ok = s_host.last_ok;
    out->switch_cover = s_host.switch_cover;
    out->fault = s_host.fault;
    out->switches = s_host.switches;
    out->fallbacks = s_host.fallbacks;
    out->switch_covers = s_host.switch_covers;
    out->manual_covers = s_host.manual_covers;
    out->last_load_ms = s_host.last_load_ms;
    out->last_fallback_ms = s_host.last_fallback_ms;
    out->ui_stack_free = s_host.ui_stack_free;
    out->stats = s_host.stats;
    companion_copy(out->script_name, sizeof out->script_name, s_host.script_name);
    companion_copy(out->last_msg, sizeof out->last_msg, s_host.last_msg);
    companion_copy(out->last_log, sizeof out->last_log, s_host.last_log);
    companion_lua_host_unlock();
}

xiaotai_err_t companion_lua_host_cmd_load(int sample_idx, uint32_t *out_seq)
{
    if (!companion_lua_host_lock()) return XIAOTAI_ERR_INVALID_STATE;
    const uint32_t gen = atomic_fetch_add(&s_load_gen, 1U) + 1U;
    const uint32_t seq = ++s_host.req_seq;
    s_host.req_cmd = COMPANION_LUA_CMD_LOAD;
    s_host.req_arg = sample_idx;
    s_host.req_gen = gen;
    s_host.req_pending = true;
    s_host.key_head = 0U;
    s_host.key_tail = 0U;
    atomic_store(&s_rescue_pending, false);
    companion_lua_host_unlock();
    atomic_store(&s_wanted, true);
    (void)xiaotai_companion_ui_sync();
    if (out_seq) *out_seq = seq;
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_cmd_fault(int fault_kind, uint32_t *out_seq)
{
    if (!companion_lua_host_lock()) return XIAOTAI_ERR_INVALID_STATE;
    const uint32_t gen = atomic_fetch_add(&s_load_gen, 1U) + 1U;
    const uint32_t seq = ++s_host.req_seq;
    s_host.req_cmd = COMPANION_LUA_CMD_FAULT;
    s_host.req_arg = fault_kind;
    s_host.req_gen = gen;
    s_host.req_pending = true;
    s_host.key_head = 0U;
    s_host.key_tail = 0U;
    atomic_store(&s_rescue_pending, false);
    companion_lua_host_unlock();
    atomic_store(&s_wanted, true);
    (void)xiaotai_companion_ui_sync();
    if (out_seq) *out_seq = seq;
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_cmd_stop(uint32_t *out_seq, bool *out_wait)
{
    atomic_store(&s_wanted, false);
    atomic_store(&s_rescue_pending, false);
    uint32_t seq = 0U;
    bool wait_close = false;
    if (!companion_lua_host_lock()) return XIAOTAI_ERR_INVALID_STATE;
    s_host.key_head = 0U;
    s_host.key_tail = 0U;
    if (s_host.mounted) {
        seq = ++s_host.req_seq;
        s_host.req_cmd = COMPANION_LUA_CMD_STOP;
        s_host.req_arg = 0;
        s_host.req_pending = true;
        wait_close = true;
    } else if (s_host.req_pending &&
               (s_host.req_cmd == COMPANION_LUA_CMD_LOAD || s_host.req_cmd == COMPANION_LUA_CMD_FAULT)) {
        s_host.req_pending = false;
    }
    companion_lua_host_unlock();
    (void)xiaotai_companion_ui_sync();
    if (out_seq) *out_seq = seq;
    if (out_wait) *out_wait = wait_close;
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_cmd_rescue(uint32_t *out_seq, bool *out_wait,
                                            uint32_t *out_fallbacks, lua_ui_err_t *out_fault)
{
    uint32_t seq = 0U, fallbacks = 0U;
    lua_ui_err_t fault = LUA_UI_OK;
    bool wait_rescue = false;
    if (!companion_lua_host_lock()) return XIAOTAI_ERR_INVALID_STATE;
    fallbacks = s_host.fallbacks;
    fault = s_host.fault;
    if (s_host.mounted && s_host.sw) {
        seq = ++s_host.req_seq;
        atomic_store(&s_rescue_seq, seq);
        ui_switch_rescue(s_host.sw);
        wait_rescue = true;
    }
    companion_lua_host_unlock();
    if (!wait_rescue) {
        atomic_store(&s_wanted, false);
        atomic_store(&s_rescue_pending, false);
        (void)xiaotai_companion_ui_sync();
    }
    if (out_seq) *out_seq = seq;
    if (out_wait) *out_wait = wait_rescue;
    if (out_fallbacks) *out_fallbacks = fallbacks;
    if (out_fault) *out_fault = fault;
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_cmd_cover(bool enable, uint32_t *out_seq)
{
    if (!atomic_load(&s_wanted)) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t seq = 0U;
    bool ok = false;
    if (!companion_lua_host_lock()) return XIAOTAI_ERR_INVALID_STATE;
    if (s_host.mounted) {
        seq = ++s_host.req_seq;
        s_host.req_cmd = COMPANION_LUA_CMD_COVER;
        s_host.req_arg = enable ? 1 : 0;
        s_host.req_pending = true;
        ok = true;
    }
    companion_lua_host_unlock();
    if (!ok) return XIAOTAI_ERR_INVALID_STATE;
    if (out_seq) *out_seq = seq;
    return XIAOTAI_OK;
}

bool companion_lua_host_wait_seq(uint32_t seq, uint32_t timeout_ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    for (;;) {
        bool done = false;
        if (companion_lua_host_lock()) {
            done = (s_host.done_seq >= seq);
            companion_lua_host_unlock();
        }
        if (done) return true;
        const int64_t rem_us = deadline - xiaotai_time_us();
        if (rem_us <= 0 || !atomic_load(&s_done_sig_ready)) return false;
        const uint32_t rem_ms = (uint32_t)((rem_us + 999) / 1000);
        (void)xiaotai_signal_take(&s_done_sig, rem_ms);
    }
}

bool companion_lua_host_enqueue_key(lua_ui_key_t key, lua_ui_key_event_t ev)
{
    if (key == LUA_UI_KEY_MAIN && ev == LUA_UI_KEY_LONG) {
        companion_lua_host_rescue();
        return true;
    }
    if (!atomic_load(&s_wanted) || !companion_lua_host_lock()) return false;
    if (!atomic_load(&s_wanted) ||
        (uint8_t)(s_host.key_head - s_host.key_tail) >= COMPANION_LUA_KEY_QUEUE_CAP) {
        companion_lua_host_unlock();
        return false;
    }
    s_host.key_q[s_host.key_head % COMPANION_LUA_KEY_QUEUE_CAP] =
        (companion_lua_key_item_t){.key = key, .ev = ev};
    s_host.key_head = (uint8_t)(s_host.key_head + 1U);
    companion_lua_host_unlock();
    return true;
}

/* ----------------------------------------------------- Public L1 bridge */

static void on_lua_exited_intent(const xiaotai_args_t *args, void *ctx)
{
    (void)ctx;
    const uint32_t exited_gen = (args && args->value > 0) ? (uint32_t)args->value : 0U;
    const uint32_t cur_gen = atomic_load(&s_load_gen);
    if (exited_gen != 0U && exited_gen < cur_gen) {
        return;
    }
    bool keep_wanted = false;
    if (companion_lua_host_lock()) {
        keep_wanted = s_host.lua_active ||
                      (s_host.req_pending &&
                       (s_host.req_cmd == COMPANION_LUA_CMD_LOAD ||
                        s_host.req_cmd == COMPANION_LUA_CMD_FAULT));
        companion_lua_host_unlock();
    }
    if (!keep_wanted) {
        atomic_store(&s_wanted, false);
        atomic_store(&s_rescue_pending, false);
        (void)xiaotai_companion_ui_sync();
    }
}

xiaotai_err_t companion_lua_host_init(void)
{
    if (!init_primitives_once()) return XIAOTAI_ERR_NO_MEM;
    atomic_store(&s_wanted, false);
    atomic_store(&s_covered, false);
    atomic_store(&s_handles_ring_call, false);
    atomic_store(&s_handles_active_call, false);
    atomic_store(&s_sync_queued, false);
    atomic_store(&s_rescue_pending, false);
    atomic_store(&s_rescue_seq, 0U);
    atomic_store(&s_load_gen, 0U);

    xiaotai_err_t err = companion_lua_saves_init();
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_intent_handle(COMPANION_LUA_INTENT_EXITED, on_lua_exited_intent, NULL);
    if (err != XIAOTAI_OK) return err;
    err = companion_lua_at_register();
    if (err != XIAOTAI_OK) return err;

    XIAOTAI_LOGI(LUA_HOST_TAG, "Lua UI host ready (saves=%zu)", companion_lua_saves_count());
    return XIAOTAI_OK;
}

xiaotai_err_t companion_lua_host_register_template(void)
{
    return xiaotai_ui_template_register(companion_lua_ui_template());
}

bool companion_lua_host_active(void) { return atomic_load(&s_wanted); }

bool companion_lua_host_is_covered(void) { return atomic_load(&s_covered); }

bool companion_lua_host_project_if_active(void *state)
{
    companion_ui_state_t *st = state;
    if (!st || !atomic_load(&s_wanted)) return false;
    st->active_page = (uint8_t)XIAOTAI_COMPANION_PAGE_AUTO;
    xiaotai_view_t view = {0};
    view.display = st->cfg.display;
    view.layer = (uint8_t)XIAOTAI_LAYER_PAGE;
    view.kind = XIAOTAI_VIEW_CUSTOM;
    view.id = LUA_HOST_VIEW_ID;
    view.custom = LUA_HOST_TEMPLATE_NAME;
    view.title = "Lua UI";
    view.flags = XIAOTAI_VIEW_MAY_SLEEP | XIAOTAI_VIEW_TIME;
    companion_show_view(st, &view, XIAOTAI_COMPANION_GROUP_STARTUP_BIND);
#if COMPANION_PHONE
    const bool ringing = (st->snap.call.state == XIAOTAI_UI_CALL_RINGING);
    const bool active_call = (st->snap.call.state != XIAOTAI_UI_CALL_IDLE && !ringing);
    const bool covered = companion_lua_host_is_covered();
    const bool need_call_overlay =
        (ringing && (covered || !atomic_load(&s_handles_ring_call))) ||
        (active_call && (covered || !atomic_load(&s_handles_active_call)));
    if (need_call_overlay) {
        companion_project_call(st, true);
    } else
#endif
    {
        companion_project_confirm_overlay(st);
    }
    return true;
}

static bool map_key_id(uint8_t key, lua_ui_key_t *out)
{
    switch (key) {
    case XIAOTAI_KEY_ID_MAIN: *out = LUA_UI_KEY_MAIN; return true;
    case XIAOTAI_KEY_ID_VOL_UP: *out = LUA_UI_KEY_VOL_UP; return true;
    case XIAOTAI_KEY_ID_VOL_DOWN: *out = LUA_UI_KEY_VOL_DOWN; return true;
    case XIAOTAI_KEY_ID_PTT: *out = LUA_UI_KEY_PTT; return true;
    case XIAOTAI_KEY_ID_CALL: *out = LUA_UI_KEY_CALL; return true;
    case XIAOTAI_KEY_ID_AUX1: *out = LUA_UI_KEY_AUX1; return true;
    case XIAOTAI_KEY_ID_AUX2: *out = LUA_UI_KEY_AUX2; return true;
    default: return false;
    }
}

static bool map_key_gesture(uint8_t kind, lua_ui_key_event_t *out)
{
    switch (kind) {
    case XIAOTAI_KEY_GESTURE_SHORT: *out = LUA_UI_KEY_TAP; return true;
    case XIAOTAI_KEY_GESTURE_DOUBLE: *out = LUA_UI_KEY_DOUBLE; return true;
    case XIAOTAI_KEY_GESTURE_LONG_700: *out = LUA_UI_KEY_LONG; return true;
    case XIAOTAI_KEY_GESTURE_HOLD_START: *out = LUA_UI_KEY_PRESS; return true;
    case XIAOTAI_KEY_GESTURE_HOLD_END: *out = LUA_UI_KEY_RELEASE; return true;
    default: return false;
    }
}

bool companion_lua_host_dispatch_key(const xiaotai_key_gesture_event_t *ev)
{
    if (!ev || !atomic_load(&s_wanted)) return false;
    if (ev->key == XIAOTAI_KEY_ID_MAIN && ev->kind == XIAOTAI_KEY_GESTURE_LONG_700) {
        companion_lua_host_rescue();
        return true;
    }
    if (atomic_load(&s_covered)) return false;

    lua_ui_key_t k = LUA_UI_KEY_MAIN;
    lua_ui_key_event_t e = LUA_UI_KEY_TAP;
    if (!map_key_id(ev->key, &k) || !map_key_gesture(ev->kind, &e)) return false;
    return companion_lua_host_enqueue_key(k, e);
}

bool companion_lua_host_poll_rescue(void *state, uint32_t raw_keys, uint32_t now_ms)
{
    companion_ui_state_t *st = state;
    if (!st || !atomic_load(&s_wanted) ||
        !(st->cfg.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) ||
        !(st->cfg.declared_keys & XIAOTAI_LIVE_KEY_CAP_MAIN)) {
        s_rescue_key_down = false;
        s_rescue_key_fired = false;
        return false;
    }
    const uint32_t keys = xiaotai_key_gesture_filter_keys(st->cfg.declared_keys, raw_keys);
    const bool pressed = (keys & XIAOTAI_LIVE_KEY_PRESSED) != 0U;
    const bool released = (keys & XIAOTAI_LIVE_KEY_RELEASED) != 0U;
    const uint32_t other_mask = XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED |
                                XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_CALL_PRESSED |
                                XIAOTAI_LIVE_KEY_AUX1_PRESSED | XIAOTAI_LIVE_KEY_AUX2_PRESSED |
                                XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED |
                                XIAOTAI_LIVE_KEY_PTT_RELEASED | XIAOTAI_LIVE_KEY_CALL_RELEASED |
                                XIAOTAI_LIVE_KEY_AUX1_RELEASED | XIAOTAI_LIVE_KEY_AUX2_RELEASED;
    bool other_active = (keys & other_mask) != 0U;
    for (unsigned i = 0U; !other_active && i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        if (i != (unsigned)XIAOTAI_KEY_ID_MAIN && st->key_state.slots[i].down) other_active = true;
    }
    if (other_active) {
        s_rescue_key_down = false;
        s_rescue_key_fired = false;
        return false;
    }
    if (pressed && released && !s_rescue_key_down) {
        return false;
    }
    if (pressed && !s_rescue_key_down) {
        s_rescue_key_down = true;
        s_rescue_key_fired = false;
        s_rescue_down_ms = now_ms;
        return false;
    }
    if (!s_rescue_key_down) {
        return false;
    }
    bool fired_now = false;
    if (!s_rescue_key_fired && (uint32_t)(now_ms - s_rescue_down_ms) >= XIAOTAI_KEY_LONG_MS) {
        s_rescue_key_fired = true;
        fired_now = true;
        companion_lua_host_rescue();
        xiaotai_key_slot_t *slot = &st->key_state.slots[XIAOTAI_KEY_ID_MAIN];
        slot->suppressed = true;
        slot->long_fired = true;
        slot->reached_3s = false;
        slot->pending_click = false;
        slot->second_click = false;
        slot->hold_active = false;
        if (released) {
            (void)xiaotai_key_gesture_consume_busy(&st->key_state, keys, now_ms);
        }
    }
    if (released) {
        s_rescue_key_down = false;
        s_rescue_key_fired = false;
    }
    return fired_now;
}

void companion_lua_host_rescue(void)
{
    if (!atomic_load(&s_wanted)) return;
    if (!companion_lua_host_lock()) {
        if (atomic_load(&s_wanted)) atomic_store(&s_rescue_pending, true);
        return;
    }
    if (s_host.sw) {
        ui_switch_rescue(s_host.sw);
    } else if (atomic_load(&s_wanted)) {
        atomic_store(&s_rescue_pending, true);
    }
    companion_lua_host_unlock();
}

void companion_lua_host_reset(void)
{
    atomic_store(&s_wanted, false);
    atomic_store(&s_covered, false);
    atomic_store(&s_handles_ring_call, false);
    atomic_store(&s_handles_active_call, false);
    atomic_store(&s_sync_queued, false);
    atomic_store(&s_rescue_pending, false);
    atomic_store(&s_rescue_seq, 0U);
    atomic_store(&s_load_gen, 0U);
    if (atomic_load(&s_lock_ready) && xiaotai_mutex_lock(&s_lock, XIAOTAI_WAIT_FOREVER)) {
        memset(&s_host, 0, sizeof s_host);
        xiaotai_mutex_unlock(&s_lock);
    } else {
        memset(&s_host, 0, sizeof s_host);
    }
    companion_lua_saves_reset();
    companion_lua_ui_reset_labels();
    s_rescue_key_down = false;
    s_rescue_key_fired = false;
    s_rescue_down_ms = 0U;
}
