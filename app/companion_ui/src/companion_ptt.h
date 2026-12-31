// SPDX-License-Identifier: MIT
#pragma once

#include "companion_ui_internal.h"
#include "companion_room.h"

#if XIAOTAI_FEATURE_ROOM
static void cancel_ptt_tail(companion_ui_state_t *st)
{
    if (st->ptt_tail_timer) xiaotai_timer_cancel(st->ptt_tail_timer);
    st->ptt_tail_timer = 0;
}

static void clear_ptt(companion_ui_state_t *st)
{
    cancel_ptt_tail(st);
    st->ptt_generation = 0;
    st->listen_pending = false;
}

/* Release belongs to the hold, even when a call takes over the controls.
 * A queued TALK need not be visible in the snapshot yet. */
static bool release_ptt(companion_ui_state_t *st)
{
    cancel_ptt_tail(st);
    if (!st->ptt_generation) return false;
    const xiaotai_err_t err = companion_post_action(XIAOTAI_UI_ROOM_LISTEN, st->ptt_generation, 0, 0, NULL);
    st->listen_pending = err == XIAOTAI_ERR_BUSY;
    if (!st->listen_pending) st->ptt_generation = 0;
    return err == XIAOTAI_OK;
}

static void finish_ptt_tail(void *ctx)
{
    companion_ui_state_t *st = ctx;
    if (!st->ptt_tail_timer) return;
    st->ptt_tail_timer = 0;
    (void)release_ptt(st);
    /* A display-less input adapter may have no next poll. Retry a busy
     * post from the freed timer slot, without granting a second tail. */
    if (st->listen_pending)
        (void)xiaotai_timer_start(10, finish_ptt_tail, st, &st->ptt_tail_timer);
}

/* Only a normal local release gets a tail. Keep the same TALK and pump
 * alive for 17 audio ticks so queued and in-flight samples can leave.
 * A duplicate release cannot extend it. Fail closed if timers are full. */
static bool end_ptt_hold(companion_ui_state_t *st)
{
    enum { PTT_TAIL_MS = 340 };
    if (!st->ptt_generation || st->ptt_tail_timer) return false;
    const xiaotai_ui_snapshot_t *s = &st->snap;
    if (!st->listen_pending && st->ptt_generation == s->room.generation &&
        s->room.state == XIAOTAI_UI_SESSION_ACTIVE && companion_room_uncovered(s) &&
        !xiaotai_timer_start(PTT_TAIL_MS, finish_ptt_tail, st, &st->ptt_tail_timer)) return true;
    return release_ptt(st);
}

static bool begin_ptt_hold(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    const uint64_t generation = s->room.generation;
    if (st->ptt_tail_timer && st->ptt_generation == generation && companion_room_uncovered(s) &&
        companion_room_view(s).connected && companion_ptt_allowed(s->actions)) {
        cancel_ptt_tail(st);
        st->listen_pending = false;
        return true;
    }
    if (st->ptt_generation || s->call.state != XIAOTAI_UI_CALL_IDLE || !companion_room_can_press(s)) return false;
    if (companion_post_action(XIAOTAI_UI_ROOM_TALK, generation, 0, 0, NULL) != XIAOTAI_OK) return false;
    st->ptt_generation = generation;
    return true;
}

static bool update_ptt(companion_ui_state_t *st)
{
    const xiaotai_ui_snapshot_t *s = &st->snap;
    if (st->ptt_generation != s->room.generation || s->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        clear_ptt(st);
    }
    /* A ringing overlay can remove a touch target before its release.
     * Physical holds receive HOLD_END from the gesture classifier. */
    const bool preempted = (!companion_room_uncovered(s) || strcmp(st->projected_room_code, s->room_code)) &&
                           !xiaotai_key_gesture_room_hold_active(&st->key_state);
    return (st->listen_pending || preempted) && release_ptt(st);
}
#endif
