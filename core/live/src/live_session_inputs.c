// SPDX-License-Identifier: MIT
/* Camera hand-over can wait for the driver. Use the existing serialized
 * session worker and only acknowledge a change on the owner after the
 * hardware fence. A delayed completion must never update another call. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI

static bool current_locked(uint64_t call, uint64_t rtc)
{
    return call && rtc && !g_live.ai.io_stopping && live_snap_locked()->call.generation == call &&
           g_live.call.rtc_gen == rtc && live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING;
}

static void queue_inputs_owner(void)
{
    live_lock_acquire();
    const uint64_t call = g_live_variant.inputs.call, rtc = g_live_variant.inputs.rtc;
    if (!current_locked(call, rtc) || g_live_variant.inputs.busy) {
        live_lock_release();
        return;
    }
    const bool muted = g_live_variant.inputs.muted;
    const bool off = g_live_variant.inputs.off;
    if (muted == !!live_snap_locked()->call_mic_muted && off == !!live_snap_locked()->call_camera_off) {
        live_lock_release();
        return;
    }
    g_live_variant.inputs.busy = true;
    const bool video = g_live.call.video_mode != XIAOTAI_VIDEO_OFF;
    live_lock_release();
    const live_ai_io_op_t op = {
        .kind = LIVE_CALL_INPUTS,
        .biz_gen = call,
        .rtc_gen = rtc,
        .talk = !muted,
        .video = video,
        .subscribe_video = !off,
    };
    if (live_sess_enqueue_ai_io(&op))
        live_sess_finish_call_owner(call, XIAOTAI_UI_HANDOVER_FAILED, true);
}

void live_sess_toggle_inputs_owner(uint64_t call, bool camera)
{
    live_lock_acquire();
    const uint64_t rtc = g_live.call.rtc_gen;
    if (!current_locked(call, rtc) ||
        (camera && (!live_snap_locked()->call.video || g_live.call.video_mode == XIAOTAI_VIDEO_OFF))) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (g_live_variant.inputs.call != call || g_live_variant.inputs.rtc != rtc || !g_live_variant.inputs.busy) {
        g_live_variant.inputs = (live_inputs_t){.call = call, .rtc = rtc,
                                        .muted = live_snap_locked()->call_mic_muted != 0,
                                        .off = live_snap_locked()->call_camera_off != 0};
    }
    /* UI actions toggle the last acknowledged value. A repeat before
     * the hardware fence requests the same target, never its inverse. */
    if (camera) g_live_variant.inputs.off = !live_snap_locked()->call_camera_off;
    else g_live_variant.inputs.muted = !live_snap_locked()->call_mic_muted;
    live_publish_locked();
    live_lock_release();
    queue_inputs_owner();
}

void live_sess_inputs_done_owner(void *unused)
{
    (void)unused;
    live_lock_acquire();
    live_inputs_t a = g_live_variant.inputs;
    if (!a.done) {
        live_lock_release();
        return;
    }
    g_live_variant.inputs.done = g_live_variant.inputs.busy = false;
    if (!current_locked(a.call, a.rtc)) {
        live_lock_release();
        return;
    }
    if (a.failed) {
        live_lock_release();
        live_sess_finish_call_owner(a.call, XIAOTAI_UI_HANDOVER_FAILED, true);
        return;
    }
    live_view_set_call_mic_muted_locked(a.sent_muted);
    live_view_set_call_camera_off_locked(a.sent_off);
    if (a.sent_off)
        live_view_set_call_video_dir_locked(g_live.call.orig_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV
                                         ? XIAOTAI_UI_CALL_VIDEO_RECVONLY : XIAOTAI_UI_CALL_VIDEO_NONE);
    else
        live_view_set_call_video_dir_locked(g_live.call.orig_video_dir);
    live_publish_locked();
    live_lock_release();
    queue_inputs_owner(); /* A different input may have changed while busy. */
}

void live_sess_inputs_worker(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool valid = current_locked(op->biz_gen, op->rtc_gen);
    const xiaotai_live_media_ops_t media = *live_media_ops();
    live_lock_release();
    if (!valid) return;
    const xiaotai_media_camera_gate_t gate = !op->video ? XIAOTAI_MEDIA_CAMERA_OFF :
        op->subscribe_video ? XIAOTAI_MEDIA_CAMERA_LIVE : XIAOTAI_MEDIA_CAMERA_BLACK;
    const bool failed = !media.set_inputs ||
        media.set_inputs(op->rtc_gen, !op->talk, gate) != XIAOTAI_MEDIA_OK;
    live_lock_acquire();
    const bool complete = current_locked(op->biz_gen, op->rtc_gen) &&
        g_live_variant.inputs.call == op->biz_gen && g_live_variant.inputs.rtc == op->rtc_gen;
    if (complete) {
        g_live_variant.inputs.sent_muted = !op->talk;
        g_live_variant.inputs.sent_off = !op->subscribe_video;
        g_live_variant.inputs.failed = failed;
        g_live_variant.inputs.done = true;
    }
    live_lock_release();
    /* The regular owner tick also consumes a completion if its queue is full. */
    if (complete) (void)xiaotai_run(live_sess_inputs_done_owner, NULL);
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
