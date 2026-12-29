// SPDX-License-Identifier: MIT
/* Unit tests for app/ui_core/src/key_gesture.c:
 * debounce, short/double/long classification, room main >=250ms PTT & <250ms
 * double-click leave, single-key vs multi-key 3s/10s disambiguation, combo
 * suppression & 5s rescue, context-switch guard, uint32_t timestamp wrap,
 * independent ptt/call, optional auxiliary keys and undeclared-key filtering. */
#include <assert.h>
#include <stdio.h>

#include "xiaotai/key_gesture.h"

static size_t step(xiaotai_key_gesture_state_t *st, uint32_t keys, uint32_t now_ms, xiaotai_key_ctx_t ctx,
                   xiaotai_key_gesture_event_t *ev)
{
    return xiaotai_key_gesture_step(st, keys, now_ms, ctx, ev, XIAOTAI_KEY_EVENTS_MAX);
}

static void test_filter_and_undeclared(void)
{
    const uint32_t all_bits =
        XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED | XIAOTAI_LIVE_KEY_VOL_UP_PRESSED |
        XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED |
        XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED | XIAOTAI_LIVE_KEY_PTT_PRESSED | XIAOTAI_LIVE_KEY_PTT_RELEASED |
        XIAOTAI_LIVE_KEY_CALL_PRESSED | XIAOTAI_LIVE_KEY_CALL_RELEASED | XIAOTAI_LIVE_KEY_AUX1_PRESSED |
        XIAOTAI_LIVE_KEY_AUX1_RELEASED | XIAOTAI_LIVE_KEY_AUX2_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED;

    /* Without EXPLICIT bit, filter drops everything. */
    assert(xiaotai_key_gesture_filter_keys(0U, all_bits) == 0U);
    /* EXPLICIT alone (keys: []): zero response. */
    assert(xiaotai_key_gesture_filter_keys(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT, all_bits) == 0U);
    /* Auxiliary keys are explicit capabilities, just like the original five. */
    assert(xiaotai_key_gesture_filter_keys(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_AUX1 |
                                               XIAOTAI_LIVE_KEY_CAP_AUX2,
                                           all_bits) == (XIAOTAI_LIVE_KEY_AUX1_PRESSED | XIAOTAI_LIVE_KEY_AUX1_RELEASED |
                                                         XIAOTAI_LIVE_KEY_AUX2_PRESSED | XIAOTAI_LIVE_KEY_AUX2_RELEASED));
    /* Only declared main passes. */
    assert(xiaotai_key_gesture_filter_keys(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
                                           all_bits) == (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED));
}

static void test_auxiliary_keys(void)
{
    static const struct {
        uint32_t cap, press, release;
        xiaotai_key_id_t id;
    } aux[] = {
        {XIAOTAI_LIVE_KEY_CAP_AUX1, XIAOTAI_LIVE_KEY_AUX1_PRESSED, XIAOTAI_LIVE_KEY_AUX1_RELEASED, XIAOTAI_KEY_ID_AUX1},
        {XIAOTAI_LIVE_KEY_CAP_AUX2, XIAOTAI_LIVE_KEY_AUX2_PRESSED, XIAOTAI_LIVE_KEY_AUX2_RELEASED, XIAOTAI_KEY_ID_AUX2},
    };
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    for (unsigned i = 0; i < 2U; ++i) {
        xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | aux[i].cap);
        assert(step(&st, aux[1U - i].press, 0U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(xiaotai_key_gesture_idle(&st));
        assert(step(&st, aux[1U - i].release, 800U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, aux[i].press, 900U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, aux[i].release, 919U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, aux[i].press, 950U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, aux[i].release, 970U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
        assert(ev[0].key == aux[i].id && ev[0].kind == XIAOTAI_KEY_GESTURE_SHORT);
        assert(step(&st, aux[i].press, 1000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, 0U, 1699U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(step(&st, 0U, 1700U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
        assert(ev[0].key == aux[i].id && ev[0].kind == XIAOTAI_KEY_GESTURE_LONG_700);
        assert(step(&st, aux[i].release, 1800U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
        assert(xiaotai_key_gesture_idle(&st));
    }
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | aux[0].cap | aux[1].cap);
    assert(step(&st, aux[0].press | aux[1].press, 10U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, aux[0].release | aux[1].release, 710U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 2U);
    assert(ev[0].key == aux[0].id && ev[1].key == aux[1].id);
    assert(ev[0].kind == XIAOTAI_KEY_GESTURE_LONG_700 && ev[1].kind == XIAOTAI_KEY_GESTURE_LONG_700);
    assert(xiaotai_key_gesture_idle(&st));
}

static void test_debounce_and_wrap(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);

    /* Unpaired release & same-poll press+release glitch -> ignored. */
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED, 120U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* Press < 20ms -> glitch ignored. */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 200U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 219U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 600U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);

    /* uint32_t millisecond wrap-around across 0xFFFFFFFF -> 0: 3s/10s still exact. */
    const uint32_t t0 = 0xFFFFFF00U;
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, t0, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, t0 + 3000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, t0 + 3500U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_REPROVISION);
}

static void test_single_vs_multi_3s_10s(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];

    /* Single-key: 3s held does not fire until release; 10s held fires immediately and latches. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 1000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 4000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 10999U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 11000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 11200U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);

    /* Multi-key: vol_up 3s fires REPROVISION; main 3s..9.9s release emits nothing. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 20000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 25000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, 26000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 29000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_UP && ev[0].kind == XIAOTAI_KEY_GESTURE_REPROVISION);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 29200U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
}

static void test_combo_repress_before_all_up(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN);

    /* Press vol_up, press vol_down, release vol_up, re-press vol_up while vol_down still down,
     * release vol_up, then release vol_down: ZERO single-key events emitted throughout! */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, 100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 140U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 500U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, 600U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 700U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 800U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* Now vol_down single tap works normally. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 900U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 960U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_DOWN && ev[0].kind == XIAOTAI_KEY_GESTURE_SHORT);
}

static void test_context_switch_cancels_stale_pending(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);

    /* Click in IDLE starts 320ms window, then incoming call arrives -> stale IDLE click canceled! */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 160U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 200U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
    assert(step(&st, 0U, 600U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));
}

static void test_room_click_then_hold_and_ptt_zero_delay(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];

    /* No ptt: quick click (<250ms) then 2nd press held >= 250ms -> HOLD_START, NOT DOUBLE! */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 100U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 160U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 260U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, 0U, 510U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_START);
    assert(xiaotai_key_gesture_room_hold_active(&st));
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 600U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(!xiaotai_key_gesture_room_hold_active(&st));

    /* Independent ptt: zero-delay press + immediate release (<20ms still emits HOLD_END!). */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_PTT);
    assert(step(&st, XIAOTAI_LIVE_KEY_PTT_PRESSED, 1000U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_PTT && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_START);
    assert(step(&st, XIAOTAI_LIVE_KEY_PTT_RELEASED, 1005U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_PTT && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_END);
}

static void test_preemption_emits_hold_end(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];

    /* 1. Main holding room PTT -> incoming call preemption MUST emit HOLD_END immediately. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 1000U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, 0U, 1250U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_START);
    assert(xiaotai_key_gesture_room_hold_active(&st));

    assert(step(&st, 0U, 1300U, XIAOTAI_KEY_CTX_RINGING, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(!xiaotai_key_gesture_room_hold_active(&st));
    /* Later release while ringing MUST NOT double-emit HOLD_END or trigger ANSWER. */
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 1400U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
    assert(step(&st, 0U, 1800U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);

    /* 2. Independent ptt holding room PTT -> preemption MUST emit HOLD_END immediately. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_PTT);
    assert(step(&st, XIAOTAI_LIVE_KEY_PTT_PRESSED, 2000U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_PTT && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_START);
    assert(step(&st, 0U, 2100U, XIAOTAI_KEY_CTX_RINGING, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_PTT && ev[0].kind == XIAOTAI_KEY_GESTURE_HOLD_END);
    assert(!xiaotai_key_gesture_room_hold_active(&st));
    assert(step(&st, XIAOTAI_LIVE_KEY_PTT_RELEASED, 2200U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
}

static void test_same_tick_threshold_and_release(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];

    /* 1. AI 700ms reached on the exact same tick as RELEASED -> MUST emit LONG_700. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 1000U, XIAOTAI_KEY_CTX_AI, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 1700U, XIAOTAI_KEY_CTX_AI, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_LONG_700);

    /* 2. Single-key IDLE: 3000ms reached on same tick as RELEASED -> REPROVISION. */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 2000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 5000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_REPROVISION);

    /* 3. Single-key IDLE: 10000ms reached on same tick as RELEASED -> FACTORY_RESET (never REPROVISION!). */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 10000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 20000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);

    /* 4. Multi-key IDLE: vol_up 3000ms on same tick as RELEASED -> REPROVISION (not dropped!). */
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, 30000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 33000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_UP && ev[0].kind == XIAOTAI_KEY_GESTURE_REPROVISION);

    /* 5. Multi-key IDLE: main 10000ms on same tick as RELEASED -> FACTORY_RESET. */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 40000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 50000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);

    /* 6. Multi-key IDLE: vol_up + vol_down 5000ms on same tick as RELEASED -> FACTORY_RESET. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 60000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 65000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_UP && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
}

static void test_combo_cross_context_suppresses_rescue(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                      XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN);

    /* 1. Combo started in IN_CALL, call ends -> IDLE, held 6s: MUST NOT fire FACTORY_RESET,
     * and single keys stay suppressed until both released. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 1000U,
                XIAOTAI_KEY_CTX_IN_CALL, ev) == 0U);
    assert(step(&st, 0U, 2000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 8000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    /* Even re-pressing vol_up while vol_down stays down MUST NOT re-arm rescue. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 8100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED, 8200U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 14000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED, 14100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 14200U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* 2. Combo started in IDLE, preempted by RINGING, returns to IDLE -> MUST NOT fire FACTORY_RESET. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 20000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 21000U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
    assert(step(&st, 0U, 22000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 29000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 29100U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* 3. After full release, a clean IDLE combo for 5000ms still fires FACTORY_RESET. */
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 30000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 35000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_UP && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 35100U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
}

static void test_double_click_320ms_strict_boundary(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    xiaotai_key_gesture_init(&st, XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN);

    /* 1. Room: 319ms gap (< 320ms) -> hits DOUBLE (leave room). */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 100U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 160U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 479U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 530U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_DOUBLE);

    /* 2. Room: exact 320ms gap -> MUST NOT hit DOUBLE (no spurious room leave!). */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 1100U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 1160U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 1480U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 1530U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(step(&st, 0U, 2000U, XIAOTAI_KEY_CTX_ROOM_ACTIVE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* 3. IDLE: exact 320ms gap -> expires first click as SHORT, second click is independent SHORT. */
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 3100U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 3160U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_PRESSED, 3480U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_SHORT);
    assert(step(&st, XIAOTAI_LIVE_KEY_RELEASED, 3530U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 3850U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_MAIN && ev[0].kind == XIAOTAI_KEY_GESTURE_SHORT);
}

static void test_busy_no_edge_preserves_active_combo_timer(void)
{
    xiaotai_key_gesture_state_t st;
    xiaotai_key_gesture_event_t ev[XIAOTAI_KEY_EVENTS_MAX];
    const uint32_t multi_caps = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN |
                                XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN;

    /* 1. Active IDLE vol_up + vol_down combo hitting transient no-edge BUSY frames
     * MUST preserve its rescue timer and still fire FACTORY_RESET at 5000ms. */
    xiaotai_key_gesture_init(&st, multi_caps);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 1000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(!xiaotai_key_gesture_consume_busy(&st, 0U, 2500U));
    assert(!xiaotai_key_gesture_consume_busy(&st, 0U, 4000U));
    assert(step(&st, 0U, 5999U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 6000U, XIAOTAI_KEY_CTX_IDLE, ev) == 1U);
    assert(ev[0].key == XIAOTAI_KEY_ID_VOL_UP && ev[0].kind == XIAOTAI_KEY_GESTURE_FACTORY_RESET);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 6100U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* 2. Active IDLE combo hitting BUSY then recovering in non-IDLE (RINGING) MUST still
     * suppress rescue across context switches! */
    xiaotai_key_gesture_init(&st, multi_caps);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 10000U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(!xiaotai_key_gesture_consume_busy(&st, 0U, 11000U));
    assert(step(&st, 0U, 12000U, XIAOTAI_KEY_CTX_RINGING, ev) == 0U);
    assert(step(&st, 0U, 13000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, 0U, 20000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(step(&st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 20100U,
                XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(xiaotai_key_gesture_idle(&st));

    /* 3. Combo newly formed DURING BUSY (unknown context) MUST stay suppressed,
     * and release edge during BUSY MUST never be lost. */
    xiaotai_key_gesture_init(&st, multi_caps);
    assert(!xiaotai_key_gesture_consume_busy(
        &st, XIAOTAI_LIVE_KEY_VOL_UP_PRESSED | XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED, 30000U));
    assert(step(&st, 0U, 36000U, XIAOTAI_KEY_CTX_IDLE, ev) == 0U);
    assert(!xiaotai_key_gesture_consume_busy(
        &st, XIAOTAI_LIVE_KEY_VOL_UP_RELEASED | XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED, 36100U));
    assert(xiaotai_key_gesture_idle(&st));
}

int main(void)
{
    test_filter_and_undeclared();
    test_auxiliary_keys();
    test_debounce_and_wrap();
    test_single_vs_multi_3s_10s();
    test_combo_repress_before_all_up();
    test_context_switch_cancels_stale_pending();
    test_room_click_then_hold_and_ptt_zero_delay();
    test_preemption_emits_hold_end();
    test_same_tick_threshold_and_release();
    test_combo_cross_context_suppresses_rescue();
    test_double_click_320ms_strict_boundary();
    test_busy_no_edge_preserves_active_combo_timer();
    puts("key_gesture: OK");
    return 0;
}
