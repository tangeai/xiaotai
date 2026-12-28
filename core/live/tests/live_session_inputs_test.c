// SPDX-License-Identifier: MIT
/* Ordered replay of the owner and the existing session worker. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "view_model_fixture.h"

static live_state_t state;
live_variant_t g_live_variant;
static bool locked, busy, failed, mic_silent;
static int requests, gates, finished, stale;
static xiaotai_media_camera_gate_t camera;
static live_ai_io_op_t queued;

live_state_t *live_state_ptr(void) { return &state; }
void live_lock_acquire(void) { assert(!locked); locked = true; }
void live_lock_release(void) { assert(locked); locked = false; }
void live_diag_count_stale(void) { ++stale; }
void live_publish_locked(void) { assert(locked); }

static xiaotai_media_status_t apply(uint64_t g, bool muted, xiaotai_media_camera_gate_t mode)
{
    assert(!locked && state.call.rtc_gen == g);
    gates++;
    camera = mode;
    mic_silent = muted;
    return failed ? XIAOTAI_MEDIA_BUSY : XIAOTAI_MEDIA_OK;
}

const xiaotai_live_media_ops_t *live_media_ops(void)
{
    static const xiaotai_live_media_ops_t ops = {.set_inputs = apply};
    return &ops;
}

xiaotai_err_t live_sess_enqueue_ai_io(const live_ai_io_op_t *op)
{
    assert(!locked && op->kind == LIVE_CALL_INPUTS);
    if (busy) return XIAOTAI_ERR_BUSY;
    ++requests;
    queued = *op;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_run(void (*fn)(void *), void *ctx)
{
    assert(!locked && fn == live_sess_inputs_done_owner && !ctx);
    return XIAOTAI_ERR_BUSY; /* regular owner tick must recover */
}

void live_sess_finish_call_owner(uint64_t generation, xiaotai_ui_call_reason_t reason, bool teardown)
{
    assert(!locked && generation == s_view.snap.call.generation);
    assert(teardown && reason == XIAOTAI_UI_HANDOVER_FAILED);
    ++finished;
    s_view.snap.call.state = 0;
}

static void begin(uint64_t call, uint64_t rtc, bool video)
{
    s_view.snap.call.generation = call;
    state.call.rtc_gen = rtc;
    s_view.snap.call.state = XIAOTAI_UI_CALL_TALKING;
    s_view.snap.call.video = video;
    state.call.video_mode = video ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF;
    s_view.snap.call_video_dir = state.call.orig_video_dir =
        video ? XIAOTAI_UI_CALL_VIDEO_SENDRECV : XIAOTAI_UI_CALL_VIDEO_NONE;
    s_view.snap.call_mic_muted = s_view.snap.call_camera_off = 0;
}

int main(void)
{
    begin(1, UINT64_C(0x100000012), true);
    live_sess_toggle_inputs_owner(1, true);
    assert(requests == 1 && !s_view.snap.call_camera_off);
    live_sess_toggle_inputs_owner(1, true);
    assert(requests == 1 && g_live_variant.inputs.off);
    live_sess_toggle_inputs_owner(1, false);
    assert(requests == 1);
    live_sess_inputs_worker(&queued);
    assert(camera == XIAOTAI_MEDIA_CAMERA_BLACK && !mic_silent && !s_view.snap.call_camera_off);
    live_sess_inputs_done_owner(NULL);
    assert(s_view.snap.call_camera_off && s_view.snap.call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY);
    assert(requests == 2 && !s_view.snap.call_mic_muted);
    live_sess_toggle_inputs_owner(1, false);
    assert(requests == 2 && g_live_variant.inputs.muted);
    live_sess_inputs_worker(&queued);
    live_sess_inputs_done_owner(NULL);
    assert(mic_silent && s_view.snap.call_mic_muted && camera == XIAOTAI_MEDIA_CAMERA_BLACK);
    assert(requests == 2 && !g_live_variant.inputs.busy);
    live_sess_toggle_inputs_owner(1, true);
    live_sess_inputs_worker(&queued);
    live_sess_inputs_done_owner(NULL);
    assert(mic_silent && !s_view.snap.call_camera_off && camera == XIAOTAI_MEDIA_CAMERA_LIVE);
    live_sess_toggle_inputs_owner(1, true);
    live_ai_io_op_t old = queued;
    live_sess_inputs_worker(&old);
    begin(2, UINT64_C(0x200000012), false);
    live_sess_inputs_done_owner(NULL);
    assert(!s_view.snap.call_camera_off && !s_view.snap.call_mic_muted);
    live_sess_inputs_worker(&old);
    assert(gates == 4);
    live_sess_toggle_inputs_owner(1, true);
    live_sess_toggle_inputs_owner(2, true);
    assert(stale == 2 && requests == 4);
    live_sess_toggle_inputs_owner(2, false);
    live_sess_inputs_worker(&queued);
    live_sess_inputs_done_owner(NULL);
    assert(s_view.snap.call_mic_muted && mic_silent && camera == XIAOTAI_MEDIA_CAMERA_OFF);
    begin(3, 777, true);
    failed = true;
    live_sess_toggle_inputs_owner(3, true);
    live_sess_inputs_worker(&queued);
    live_sess_inputs_done_owner(NULL);
    assert(finished == 1 && !s_view.snap.call_camera_off);
    begin(4, 778, true);
    busy = true;
    live_sess_toggle_inputs_owner(4, false);
    assert(finished == 2 && !s_view.snap.call_mic_muted);
    puts("call inputs: ordered gates, late completion, redial, audio only and fail-closed passed");
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
