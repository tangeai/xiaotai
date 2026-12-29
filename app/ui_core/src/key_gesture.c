// SPDX-License-Identifier: MIT
/* Layer-1 pure C key gesture classifier, debounce filter, combo-key suppressor,
 * and anti-conflict timing engine. */
#include "xiaotai/key_gesture.h"

#include "key_policy.h"

typedef struct {
    uint32_t cap_bit;
    uint32_t pressed_bit;
    uint32_t released_bit;
} key_bit_map_t;

static const key_bit_map_t k_key_map[XIAOTAI_KEY_ID_COUNT] = {
    [XIAOTAI_KEY_ID_MAIN] = {XIAOTAI_LIVE_KEY_CAP_MAIN, XIAOTAI_LIVE_KEY_PRESSED, XIAOTAI_LIVE_KEY_RELEASED},
    [XIAOTAI_KEY_ID_VOL_UP] = {XIAOTAI_LIVE_KEY_CAP_VOL_UP, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED,
                               XIAOTAI_LIVE_KEY_VOL_UP_RELEASED},
    [XIAOTAI_KEY_ID_VOL_DOWN] = {XIAOTAI_LIVE_KEY_CAP_VOL_DOWN, XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED,
                                 XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED},
    [XIAOTAI_KEY_ID_PTT] = {XIAOTAI_LIVE_KEY_CAP_PTT, XIAOTAI_LIVE_KEY_PTT_PRESSED, XIAOTAI_LIVE_KEY_PTT_RELEASED},
    [XIAOTAI_KEY_ID_CALL] = {XIAOTAI_LIVE_KEY_CAP_CALL, XIAOTAI_LIVE_KEY_CALL_PRESSED,
                             XIAOTAI_LIVE_KEY_CALL_RELEASED},
    [XIAOTAI_KEY_ID_AUX1] = {XIAOTAI_LIVE_KEY_CAP_AUX1, XIAOTAI_LIVE_KEY_AUX1_PRESSED,
                             XIAOTAI_LIVE_KEY_AUX1_RELEASED},
    [XIAOTAI_KEY_ID_AUX2] = {XIAOTAI_LIVE_KEY_CAP_AUX2, XIAOTAI_LIVE_KEY_AUX2_PRESSED,
                             XIAOTAI_LIVE_KEY_AUX2_RELEASED},
};

static bool key_declared(uint32_t declared_keys, xiaotai_key_id_t id)
{
    if ((unsigned int)id >= (unsigned int)XIAOTAI_KEY_ID_COUNT) return false;
    if ((declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U) return false;
    return (declared_keys & k_key_map[id].cap_bit) != 0U;
}

static bool has_vol_up(const xiaotai_key_gesture_state_t *st)
{
    return key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_UP);
}

static bool has_ptt(const xiaotai_key_gesture_state_t *st)
{
    return key_declared(st->declared_keys, XIAOTAI_KEY_ID_PTT);
}

static void emit_event(xiaotai_key_gesture_event_t *out, size_t cap, size_t *count, xiaotai_key_id_t key,
                       xiaotai_key_gesture_kind_t kind)
{
    if (!out || !count || *count >= cap || kind == XIAOTAI_KEY_GESTURE_NONE) return;
    out[*count].key = key;
    out[*count].kind = kind;
    ++(*count);
}

static bool needs_double_window(xiaotai_key_id_t id, xiaotai_key_ctx_t ctx)
{
    if (binding(ctx, id, XIAOTAI_KEY_GESTURE_DOUBLE)) return true;
    if (id == XIAOTAI_KEY_ID_MAIN) {
        return ctx == XIAOTAI_KEY_CTX_IDLE || ctx == XIAOTAI_KEY_CTX_AI || ctx == XIAOTAI_KEY_CTX_RINGING ||
               ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE || ctx == XIAOTAI_KEY_CTX_ROOM_CONNECTING;
    }
    if (id == XIAOTAI_KEY_ID_CALL) {
        return ctx == XIAOTAI_KEY_CTX_RINGING;
    }
    return false;
}

static bool allows_700ms_long(xiaotai_key_id_t id, xiaotai_key_ctx_t ctx)
{
    if (binding(ctx, id, XIAOTAI_KEY_GESTURE_LONG_700)) return true;
    if (id == XIAOTAI_KEY_ID_AUX1 || id == XIAOTAI_KEY_ID_AUX2) return true;
    if (id == XIAOTAI_KEY_ID_MAIN) {
        return ctx == XIAOTAI_KEY_CTX_AI || ctx == XIAOTAI_KEY_CTX_RINGING;
    }
    if (id == XIAOTAI_KEY_ID_CALL) {
        return ctx == XIAOTAI_KEY_CTX_RINGING;
    }
    return false;
}

static bool allows_main_room_ptt(const xiaotai_key_gesture_state_t *st, xiaotai_key_ctx_t ctx)
{
    return ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE && !has_ptt(st);
}

void xiaotai_key_gesture_init(xiaotai_key_gesture_state_t *st, uint32_t declared_keys)
{
    if (!st) return;
    memset(st, 0, sizeof *st);
    st->declared_keys = declared_keys;
}

uint32_t xiaotai_key_gesture_filter_keys(uint32_t declared_keys, uint32_t raw_keys)
{
    if ((declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U) return 0U;
    uint32_t allowed = 0U;
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        if ((declared_keys & k_key_map[i].cap_bit) != 0U) {
            allowed |= k_key_map[i].pressed_bit | k_key_map[i].released_bit;
        }
    }
    return raw_keys & allowed;
}

bool xiaotai_key_gesture_idle(const xiaotai_key_gesture_state_t *st)
{
    if (!st) return true;
    if (st->combo_active || st->combo_suppress) return false;
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        const xiaotai_key_slot_t *s = &st->slots[i];
        if (s->down || s->pending_click || s->hold_active) return false;
    }
    return true;
}

bool xiaotai_key_gesture_room_hold_active(const xiaotai_key_gesture_state_t *st)
{
    if (!st) return false;
    return st->slots[XIAOTAI_KEY_ID_MAIN].hold_active || st->slots[XIAOTAI_KEY_ID_PTT].hold_active;
}

void xiaotai_key_gesture_cancel_room_hold(xiaotai_key_gesture_state_t *st)
{
    if (!st) return;
    static const xiaotai_key_id_t k_room_keys[2] = {XIAOTAI_KEY_ID_MAIN, XIAOTAI_KEY_ID_PTT};
    for (unsigned i = 0U; i < 2U; ++i) {
        xiaotai_key_slot_t *s = &st->slots[k_room_keys[i]];
        if (s->hold_active || s->down) {
            s->hold_active = false;
            s->suppressed = true;
            s->pending_click = false;
            s->second_click = false;
        }
    }
}

void xiaotai_key_gesture_suppress_combo_rescue(xiaotai_key_gesture_state_t *st)
{
    if (!st) return;
    if (st->combo_active || st->combo_suppress) {
        st->combo_fired = true;
    }
}

bool xiaotai_key_gesture_consume_busy(xiaotai_key_gesture_state_t *st, uint32_t filtered_keys, uint32_t now_ms)
{
    if (!st) return false;
    bool released_hold = false;

    /* Pass 1: record press edges as suppressed so BUSY never drops presses or
     * emits actions from a stale context. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        const bool pressed = (filtered_keys & k_key_map[i].pressed_bit) != 0U;
        const bool released = (filtered_keys & k_key_map[i].released_bit) != 0U;
        xiaotai_key_slot_t *s = &st->slots[i];
        if (pressed && released && !s->down) continue;
        if (pressed && !s->down) {
            s->down = true;
            s->pressed_at_ms = now_ms;
            s->suppressed = true;
            s->hold_active = false;
            s->long_fired = false;
            s->reached_3s = false;
            s->pending_click = false;
            s->second_click = false;
        }
    }

    if (key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_UP) &&
        key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_DOWN)) {
        xiaotai_key_slot_t *up = &st->slots[XIAOTAI_KEY_ID_VOL_UP];
        xiaotai_key_slot_t *dn = &st->slots[XIAOTAI_KEY_ID_VOL_DOWN];
        if (up->down && dn->down) {
            if (!st->combo_active) {
                /* Combo newly formed during BUSY (unknown context): suppress rescue
                 * so a non-IDLE combo can never fire later. If combo_active was
                 * already true, preserve its in-progress rescue timer across transient
                 * no-edge BUSY frames; cross-context switches still suppress on recovery. */
                st->combo_active = true;
                st->combo_suppress = true;
                st->combo_fired = true;
                st->combo_started_ms = now_ms;
            }
            up->suppressed = true;
            up->pending_click = false;
            up->second_click = false;
            up->reached_3s = false;
            dn->suppressed = true;
            dn->pending_click = false;
            dn->second_click = false;
            dn->reached_3s = false;
        }
    }

    /* Pass 2: always consume release edges so no key remains stuck down across BUSY. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        const bool pressed = (filtered_keys & k_key_map[i].pressed_bit) != 0U;
        const bool released = (filtered_keys & k_key_map[i].released_bit) != 0U;
        xiaotai_key_slot_t *s = &st->slots[i];
        if (pressed && released && !s->down) continue;
        if (released && s->down) {
            if (s->hold_active &&
                (i == (unsigned)XIAOTAI_KEY_ID_MAIN || i == (unsigned)XIAOTAI_KEY_ID_PTT)) {
                released_hold = true;
            }
            s->down = false;
            s->hold_active = false;
            s->suppressed = false;
            s->long_fired = false;
            s->reached_3s = false;
            s->pending_click = false;
            s->second_click = false;
            s->has_released = true;
            s->released_at_ms = now_ms;
        }
    }

    if (key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_UP) &&
        key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_DOWN)) {
        xiaotai_key_slot_t *up = &st->slots[XIAOTAI_KEY_ID_VOL_UP];
        xiaotai_key_slot_t *dn = &st->slots[XIAOTAI_KEY_ID_VOL_DOWN];
        if (!up->down || !dn->down) {
            st->combo_active = false;
            if (st->combo_suppress) {
                if (up->down) up->suppressed = true;
                if (dn->down) dn->suppressed = true;
                if (!up->down && !dn->down) {
                    st->combo_suppress = false;
                    st->combo_fired = false;
                }
            }
        }
    }

    return released_hold;
}

static void handle_context_change(xiaotai_key_gesture_state_t *st, xiaotai_key_ctx_t ctx,
                                  xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    if (!st->has_ctx) {
        st->has_ctx = true;
        st->last_ctx = ctx;
        return;
    }
    if (st->last_ctx == ctx) return;
    st->last_ctx = ctx;
    if (st->combo_active || st->combo_suppress) {
        /* Suppress combo rescue across context switches while keeping single keys blocked. */
        st->combo_fired = true;
    }
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        xiaotai_key_slot_t *s = &st->slots[i];
        s->pending_click = false;
        s->second_click = false;
        if (ctx != XIAOTAI_KEY_CTX_ROOM_ACTIVE && s->hold_active) {
            s->hold_active = false;
            emit_event(out, cap, count, (xiaotai_key_id_t)i, XIAOTAI_KEY_GESTURE_HOLD_END);
        }
        if (s->down) {
            /* Suppress a key carried across a business context change so releasing
             * it never fires a stale action in the new context. */
            s->suppressed = true;
        } else {
            s->hold_active = false;
        }
    }
}

static void update_vol_combo(xiaotai_key_gesture_state_t *st, uint32_t now_ms, xiaotai_key_ctx_t ctx,
                             xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    xiaotai_key_slot_t *up = &st->slots[XIAOTAI_KEY_ID_VOL_UP];
    xiaotai_key_slot_t *dn = &st->slots[XIAOTAI_KEY_ID_VOL_DOWN];

    if (up->down && dn->down) {
        if (!st->combo_active) {
            const bool fresh_idle_combo = !st->combo_suppress && ctx == XIAOTAI_KEY_CTX_IDLE &&
                                          !up->suppressed && !dn->suppressed;
            st->combo_active = true;
            st->combo_suppress = true;
            st->combo_fired = !fresh_idle_combo;
            st->combo_started_ms = now_ms;
            /* Immediately suppress both member keys for the rest of this combo. */
            up->suppressed = true;
            up->pending_click = false;
            up->second_click = false;
            up->reached_3s = false;
            dn->suppressed = true;
            dn->pending_click = false;
            dn->second_click = false;
            dn->reached_3s = false;
        } else if (!st->combo_fired &&
                   g_xiaotai_product_policy.interaction.rescue_key.combo_mode != XIAOTAI_POLICY_DISABLED && ctx == XIAOTAI_KEY_CTX_IDLE &&
                   (uint32_t)(now_ms - st->combo_started_ms) >= XIAOTAI_KEY_COMBO_RESCUE_MS) {
            st->combo_fired = true;
            emit_event(out, cap, count, XIAOTAI_KEY_ID_VOL_UP, XIAOTAI_KEY_GESTURE_FACTORY_RESET);
        }
        return;
    }

    /* Keep suppressing member keys until ALL participating combo keys are released. */
    st->combo_active = false;
    if (st->combo_suppress) {
        if (up->down) up->suppressed = true;
        if (dn->down) dn->suppressed = true;
        if (!up->down && !dn->down) {
            st->combo_suppress = false;
            st->combo_fired = false;
        }
    }
}

static void handle_key_press(xiaotai_key_gesture_state_t *st, xiaotai_key_id_t id, uint32_t now_ms,
                             xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    xiaotai_key_slot_t *s = &st->slots[id];
    if (s->down) return; /* Ignore duplicate pressed edge while already held. */

    const bool is_vol_member = (id == XIAOTAI_KEY_ID_VOL_UP || id == XIAOTAI_KEY_ID_VOL_DOWN);
    const bool combo_blocking = is_vol_member && st->combo_suppress;

    /* Reject contact re-bounce immediately after a release, unless independent
     * room PTT needs zero-delay activation. */
    const bool zero_delay_ptt = (id == XIAOTAI_KEY_ID_PTT && ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE);
    if (!zero_delay_ptt && s->has_released &&
        (uint32_t)(now_ms - s->released_at_ms) < KEY_TIME(debounce_ms, XIAOTAI_KEY_DEBOUNCE_MS)) {
        s->down = true;
        s->suppressed = true;
        s->pressed_at_ms = now_ms;
        return;
    }

    s->down = true;
    s->pressed_at_ms = now_ms;
    s->suppressed = combo_blocking;
    s->hold_active = false;
    s->long_fired = false;
    s->reached_3s = false;
    s->second_click = false;

    if (combo_blocking) {
        s->pending_click = false;
        return;
    }

    if (zero_delay_ptt) {
        s->pending_click = false;
        s->hold_active = true;
        emit_event(out, cap, count, XIAOTAI_KEY_ID_PTT, XIAOTAI_KEY_GESTURE_HOLD_START);
        return;
    }

    if (s->pending_click && needs_double_window(id, ctx) &&
        (uint32_t)(now_ms - s->released_at_ms) < KEY_TIME(double_window_ms, XIAOTAI_KEY_DOUBLE_WINDOW_MS)) {
        s->pending_click = false;
        s->second_click = true;
    }
}

static void handle_key_release(xiaotai_key_gesture_state_t *st, xiaotai_key_id_t id, uint32_t now_ms,
                               xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    xiaotai_key_slot_t *s = &st->slots[id];
    if (!s->down) return; /* Boot-held or unpaired release edge: ignore safely. */

    const uint32_t held_ms = (uint32_t)(now_ms - s->pressed_at_ms);
    const bool was_hold = s->hold_active;
    const bool was_suppressed = s->suppressed;
    const bool was_long = s->long_fired;
    const bool was_3s = s->reached_3s;
    const bool was_second = s->second_click;

    s->down = false;
    s->hold_active = false;
    s->suppressed = false;
    s->long_fired = false;
    s->reached_3s = false;
    s->second_click = false;
    s->has_released = true;
    s->released_at_ms = now_ms;

    /* Always release an active PTT hold on key up (never blocked by debounce). */
    if (was_hold) {
        s->pending_click = false;
        emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_HOLD_END);
        return;
    }

    if (was_suppressed || was_long) {
        s->pending_click = false;
        return;
    }

    /* Reject sub-debounce glitch presses (< 20 ms). */
    if (held_ms < KEY_TIME(debounce_ms, XIAOTAI_KEY_DEBOUNCE_MS)) {
        return;
    }

    /* Single-key board (no vol_up): idle main release with 3s <= held < 10s
     * triggers REPROVISION strictly on release (never interrupting a 10s rescue hold). */
    if (id == XIAOTAI_KEY_ID_MAIN && ctx == XIAOTAI_KEY_CTX_IDLE && !has_vol_up(st) &&
        (was_3s || held_ms >= KEY_TIME(reprovision_ms, XIAOTAI_KEY_REPROVISION_MS)) && held_ms < rescue_hold_ms()) {
        s->pending_click = false;
        emit_event(out, cap, count, XIAOTAI_KEY_ID_MAIN, XIAOTAI_KEY_GESTURE_REPROVISION);
        return;
    }

    /* In room states, quick clicks for double-click leave must be < 250ms
     * (whether independent ptt is declared or main falls back to PTT). */
    if (id == XIAOTAI_KEY_ID_MAIN &&
        (ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE || ctx == XIAOTAI_KEY_CTX_ROOM_CONNECTING) &&
        held_ms >= KEY_TIME(room_ptt_ms, XIAOTAI_KEY_ROOM_PTT_MS)) {
        s->pending_click = false;
        return;
    }

    /* Presses >= 700ms are never short clicks or double clicks (also enforces
     * removal of legacy 0.7s idle room-join hold). */
    if (held_ms >= KEY_TIME(long_ms, XIAOTAI_KEY_LONG_MS)) {
        s->pending_click = false;
        return;
    }

    if (was_second && needs_double_window(id, ctx)) {
        s->pending_click = false;
        emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_DOUBLE);
        return;
    }

    if (needs_double_window(id, ctx)) {
        s->pending_click = true;
        return;
    }

    /* Volume, idle ptt, in-call main/call, bind-confirm main: immediate short on release. */
    emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_SHORT);
}

static void evaluate_pending_clicks(xiaotai_key_gesture_state_t *st, xiaotai_key_id_t id, uint32_t now_ms,
                                    xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    xiaotai_key_slot_t *s = &st->slots[id];
    /* Expire single click at exact >= 320ms boundary (double-click requires strictly < 320ms). */
    if (!s->down && s->pending_click && (uint32_t)(now_ms - s->released_at_ms) >= KEY_TIME(double_window_ms, XIAOTAI_KEY_DOUBLE_WINDOW_MS)) {
        s->pending_click = false;
        /* In room states, a single short click on main does nothing (only double-click leaves). */
        if (id == XIAOTAI_KEY_ID_MAIN && !binding(ctx, id, XIAOTAI_KEY_GESTURE_SHORT) &&
            (ctx == XIAOTAI_KEY_CTX_ROOM_ACTIVE || ctx == XIAOTAI_KEY_CTX_ROOM_CONNECTING)) {
            return;
        }
        emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_SHORT);
    }
}

static void evaluate_hold_timers(xiaotai_key_gesture_state_t *st, xiaotai_key_id_t id, uint32_t keys, uint32_t now_ms,
                                 xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out, size_t cap, size_t *count)
{
    xiaotai_key_slot_t *s = &st->slots[id];
    if (!s->down || s->suppressed || s->long_fired) return;

    const uint32_t held_ms = (uint32_t)(now_ms - s->pressed_at_ms);

    /* Room main fallback PTT: hold >= 250ms opens mic immediately while still held. */
    if (id == XIAOTAI_KEY_ID_MAIN && allows_main_room_ptt(st, ctx) && !s->hold_active &&
        (keys & k_key_map[id].released_bit) == 0U && held_ms >= KEY_TIME(room_ptt_ms, XIAOTAI_KEY_ROOM_PTT_MS)) {
        s->hold_active = true;
        s->pending_click = false;
        s->second_click = false;
        emit_event(out, cap, count, XIAOTAI_KEY_ID_MAIN, XIAOTAI_KEY_GESTURE_HOLD_START);
        return;
    }

    if (binding(ctx, id, XIAOTAI_KEY_GESTURE_HOLD_START) && !s->hold_active &&
        held_ms >= KEY_TIME(long_ms, XIAOTAI_KEY_LONG_MS)) {
        s->hold_active = true;
        s->pending_click = false;
        emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_HOLD_START);
        return;
    }
    if (s->hold_active) return;

    /* Regular 700ms long press, including product-defined auxiliary gestures. */
    if (allows_700ms_long(id, ctx) && held_ms >= KEY_TIME(long_ms, XIAOTAI_KEY_LONG_MS)) {
        s->long_fired = true;
        s->pending_click = false;
        s->second_click = false;
        emit_event(out, cap, count, id, XIAOTAI_KEY_GESTURE_LONG_700);
        return;
    }

    /* Idle main 3s/10s tiered disambiguation. */
    if (id == XIAOTAI_KEY_ID_MAIN && ctx == XIAOTAI_KEY_CTX_IDLE) {
        if (held_ms >= rescue_hold_ms()) {
            s->long_fired = true;
            s->reached_3s = false;
            s->pending_click = false;
            s->second_click = false;
            if (g_xiaotai_product_policy.interaction.rescue_key.mode != XIAOTAI_POLICY_DISABLED)
                emit_event(out, cap, count, XIAOTAI_KEY_ID_MAIN, XIAOTAI_KEY_GESTURE_FACTORY_RESET);
            return;
        }
        if (!has_vol_up(st) && held_ms >= KEY_TIME(reprovision_ms, XIAOTAI_KEY_REPROVISION_MS)) {
            /* Mark 3s reached without firing yet: wait for release < 10s so
             * continuing to 10s rescue is never interrupted. */
            s->reached_3s = true;
            s->pending_click = false;
            s->second_click = false;
        }
        return;
    }

    /* Multi-key idle vol_up 3s reprovision (blocked while vol combo is active). */
    if (id == XIAOTAI_KEY_ID_VOL_UP && ctx == XIAOTAI_KEY_CTX_IDLE && !st->combo_active &&
        !st->combo_suppress && held_ms >= KEY_TIME(reprovision_ms, XIAOTAI_KEY_REPROVISION_MS)) {
        s->long_fired = true;
        s->pending_click = false;
        emit_event(out, cap, count, XIAOTAI_KEY_ID_VOL_UP, XIAOTAI_KEY_GESTURE_REPROVISION);
    }
}

size_t xiaotai_key_gesture_step(xiaotai_key_gesture_state_t *st, uint32_t raw_keys, uint32_t now_ms,
                                xiaotai_key_ctx_t ctx, xiaotai_key_gesture_event_t *out_events, size_t capacity)
{
    if (!st || !out_events || capacity == 0U) return 0U;

    const uint32_t keys = xiaotai_key_gesture_filter_keys(st->declared_keys, raw_keys);
    size_t count = 0U;

#ifdef HAS_GENERATED_POLICY
    const xiaotai_key_ctx_t previous = st->has_ctx ? st->last_ctx : ctx;
#endif
    handle_context_change(st, ctx, out_events, capacity, &count);

    /* Expire any single-click whose <320ms double-click window has already elapsed
     * before applying new press edges at now_ms. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        if (!key_declared(st->declared_keys, (xiaotai_key_id_t)i)) continue;
        evaluate_pending_clicks(st, (xiaotai_key_id_t)i, now_ms, ctx, out_events, capacity, &count);
    }

    /* Pass 1: apply press edges first so simultaneous vol_up + vol_down press
     * enters combo suppression before any single-key timer or release runs. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        const bool pressed = (keys & k_key_map[i].pressed_bit) != 0U;
        const bool released = (keys & k_key_map[i].released_bit) != 0U;
        if (pressed && released && !st->slots[i].down) {
            /* Same-poll press+release on an idle key is a 0ms bounce glitch. */
            continue;
        }
        if (pressed) {
            handle_key_press(st, (xiaotai_key_id_t)i, now_ms, ctx, out_events, capacity, &count);
        }
    }

    /* Update vol_up + vol_down combo suppression & 5s rescue timer before releases/single timers. */
    if (key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_UP) &&
        key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_DOWN)) {
        update_vol_combo(st, now_ms, ctx, out_events, capacity, &count);
    }

    /* Pass 2: advance hold thresholds at now_ms BEFORE processing release edges so
     * same-tick threshold arrival (700ms / 3s / 10s) + release is never lost. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        if (!key_declared(st->declared_keys, (xiaotai_key_id_t)i)) continue;
        evaluate_hold_timers(st, (xiaotai_key_id_t)i, keys, now_ms, ctx, out_events, capacity, &count);
    }

    /* Pass 3: process release edges. */
    for (unsigned i = 0U; i < (unsigned)XIAOTAI_KEY_ID_COUNT; ++i) {
        const bool pressed = (keys & k_key_map[i].pressed_bit) != 0U;
        const bool released = (keys & k_key_map[i].released_bit) != 0U;
        if (pressed && released && !st->slots[i].down) continue;
        if (released) {
            handle_key_release(st, (xiaotai_key_id_t)i, now_ms, ctx, out_events, capacity, &count);
        }
    }

    /* Re-evaluate combo release cleanup after both releases have been applied. */
    if (key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_UP) &&
        key_declared(st->declared_keys, XIAOTAI_KEY_ID_VOL_DOWN)) {
        update_vol_combo(st, now_ms, ctx, out_events, capacity, &count);
    }

#ifdef HAS_GENERATED_POLICY
    size_t retained = 0;
    for (size_t i = 0; i < count; ++i) {
        const xiaotai_key_gesture_event_t ev = out_events[i];
        const xiaotai_key_ctx_t origin = ev.kind == XIAOTAI_KEY_GESTURE_HOLD_END ? previous : ctx;
        const xiaotai_key_binding_rule_t *rule = binding(origin, ev.key, ev.kind);
        if (rule) dispatch_binding(rule->action, ev.kind);
        else out_events[retained++] = ev;
    }
    count = retained;
#endif
    return count;
}
