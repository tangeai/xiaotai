// SPDX-License-Identifier: MIT
/* Unit tests for app/status_panel/src/key_gesture.c:
 * debounce, short/double/long classification, room main >=250ms PTT & <250ms
 * double-click leave, single-key vs multi-key 3s/10s disambiguation, combo
 * suppression & 5s rescue, context-switch guard, uint32_t timestamp wrap,
 * independent ptt/call, and undeclared/aux1/aux2 zero response. */
#include <assert.h>
#include <stdio.h>

#include "key_gesture.h"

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
    /* aux1 / aux2 always stripped even when declared. */
    assert(xiaotai_key_gesture_filter_keys(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_AUX1 |
                                               XIAOTAI_LIVE_KEY_CAP_AUX2,
                                           all_bits) == 0U);
    /* Only declared main passes. */
    assert(xiaotai_key_gesture_filter_keys(XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | XIAOTAI_LIVE_KEY_CAP_MAIN,
                                           all_bits) == (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_RELEASED));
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

int main(void)
{
    test_filter_and_undeclared();
    test_debounce_and_wrap();
    test_single_vs_multi_3s_10s();
    test_combo_repress_before_all_up();
    test_context_switch_cancels_stale_pending();
    test_room_click_then_hold_and_ptt_zero_delay();
    puts("key_gesture: OK");
    return 0;
}
