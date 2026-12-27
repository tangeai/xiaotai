// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/ai_wire.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
#endif
#include "xiaotai/port/log.h"

void live_sess_cancel_ai_connect_timer_locked(void)
{
    if (g_live.ai_connect_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_connect_timer_id);
        g_live.ai_connect_timer_id = 0U;
    }
    g_live.ai_connect_timer_gen = 0U;
}

void live_sess_cancel_ai_handshake_timer_locked(void)
{
    if (g_live.ai_handshake_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_handshake_timer_id);
        g_live.ai_handshake_timer_id = 0U;
    }
    g_live.ai_handshake_timer_gen = 0U;
}

void live_sess_clear_ai_handoff_locked(void)
{
    g_live.ai_transfer = AI_FREE;
    g_live.ai_reply = AI_EMPTY;
    g_live.ai_handoff_reply_failed = false;
    g_live.ai_handoff_remote_ended = false;
    g_live.ai_handoff_cancel_biz_gen = 0U;
    g_live.ai_handoff_remote_end_rtc_gen = 0U;
    xiaotai_live_wipe(&g_live.ai_handoff, sizeof g_live.ai_handoff);
}

void live_sess_clear_ai_handoff_target_locked(void)
{
    g_live.ai_target = AI_EMPTY;
    g_live.ai_handoff_target_kind = LIVE_AI_HANDOFF_NONE;
    g_live.ai_handoff_target_biz_gen = 0U;
    g_live.ai_handoff_target_rtc_gen = 0U;
    g_live.ai_handoff_target_online_gen = 0U;
    g_live.ai_handoff_target_err = XIAOTAI_OK;
    g_live.ai_handoff_target_stage = NULL;
    g_live.ai_handoff_target_pending_room_id[0] = '\0';
    xiaotai_live_wipe(g_live.ai_handoff_target_call_room, sizeof g_live.ai_handoff_target_call_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_room, sizeof g_live.ai_handoff_target_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_access_ref, sizeof g_live.ai_handoff_target_access_ref);
}

void live_sess_clear_ai_protocol_locked(void)
{
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    g_live.ai_role_id[0] = '\0';
    g_live.ai_request_id[0] = '\0';
    g_live.ai_phase = ai_next(g_live.ai_phase, AI_RELEASE);
    live_view_clear_caption_locked();
    g_live.ai_round_started = false;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    g_live.ai_drain_deadline = 0;
    g_live.ai_interrupt_size = 0;
    xiaotai_live_wipe(g_live.ai_interrupt_packet, sizeof g_live.ai_interrupt_packet);
#endif
    g_live.ai_failure = AI_FAIL_NONE;
    g_live.ai_fail_biz_gen = 0U;
    g_live.ai_fail_rtc_gen = 0U;
    g_live.ai_fail_stage = NULL;
    g_live.ai_fail_err = XIAOTAI_OK;
    live_view_set_ai_phase_locked(XIAOTAI_UI_AI_IDLE);
    live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
    live_view_set_ai_level_locked(0U);
}

static void format_ai_request_id(uint64_t rtc_gen, char out[XIAOTAI_AI_WIRE_REQUEST_ID_MAX])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = ((uint64_t)xiaotai_time_us() << 16) ^ (rtc_gen * UINT64_C(0x9E3779B97F4A7C15));
    if (x == 0U) x = rtc_gen ? rtc_gen : 1U;
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(x >> ((15U - i) * 4U)) & 0xFU];
    }
    out[16] = '\0';
}

void live_sess_fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                  bool stop_rtc)
{
    bool matched = false;
    bool rtc_started = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
        live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        matched = true;
        rtc_started = (g_live.fg_resources & LIVE_RTC);
        if (stop_rtc && rtc_gen != 0U && rtc_started && (g_live.ai_worker & AI_RUNNING)) {
            g_live.ai_cancel_drain_rtc_gen = rtc_gen;
        }
        g_live.fg_rtc_gen = 0U;
        g_live.fg_resources &= ~LIVE_RTC;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_view_set_ai_elapsed_s_locked(0U);
        g_live.ai_start_us = 0;
        g_live.fg_resources &= ~LIVE_ACCESS;
        live_sess_clear_ai_protocol_locked();
        live_sess_clear_ai_handoff_locked();
        live_view_count_last_failures_locked();
        live_publish_locked();
    }
    live_lock_release();

    if (!matched) {
        live_diag_count_stale();
        return;
    }

    XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d",
                 stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)err);
    bool hold_lease_for_drain = false;
    if (rtc_gen != 0U) {
        (void)live_sess_stop_pump_if_running(rtc_gen);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        if (stop_rtc && rtc_started) {
            const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(rtc_gen);
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.call.handover_drain_err = XIAOTAI_OK;
                if (g_live.fg_lease.active && !g_live.ai_io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            live_lock_release();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        }
    }
    if (!hold_lease_for_drain) {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }
}

void live_sess_flush_pending_ai_fail_owner(void)
{
    bool has_fail = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    const char *stage = NULL;
    xiaotai_err_t err = XIAOTAI_OK;
    bool stop_rtc = false;

    live_lock_acquire();
    if (g_live.ai_failure != AI_FAIL_NONE) {
        has_fail = true;
        biz_gen = g_live.ai_fail_biz_gen;
        rtc_gen = g_live.ai_fail_rtc_gen;
        stage = g_live.ai_fail_stage;
        err = g_live.ai_fail_err;
        stop_rtc = g_live.ai_failure == AI_FAIL_STOP_RTC;
        g_live.ai_failure = AI_FAIL_NONE;
        g_live.ai_fail_biz_gen = 0U;
        g_live.ai_fail_rtc_gen = 0U;
        g_live.ai_fail_stage = NULL;
        g_live.ai_fail_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (has_fail) {
        live_sess_fail_ai_session_owner(biz_gen, rtc_gen, stage, err, stop_rtc);
    }

    /* Owner safety net: if an earlier off-owner drain handoff hit a full
     * xiaotai_run queue, arm the 80ms drain retry timer here on owner. */
    live_sess_arm_drain_retry_owner();
}

/* ------------------------------------------- AI timers & lifecycle */

static void on_ai_connect_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool timed_out = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_connect_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        ai_timeout_due(g_live.ai_phase, AI_CONNECTING)) {
        g_live.ai_connect_timer_id = 0U;
        g_live.ai_connect_timer_gen = 0U;
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        rtc_started = (g_live.fg_resources & LIVE_RTC);
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "connect_timeout", XIAOTAI_ERR_TIMEOUT, rtc_started);
}

static void on_ai_handshake_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool timed_out = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_handshake_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        ai_timeout_due(g_live.ai_phase, AI_WAIT_ACK)) {
        g_live.ai_handshake_timer_id = 0U;
        g_live.ai_handshake_timer_gen = 0U;
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "start_session_timeout", XIAOTAI_ERR_TIMEOUT, true);
}

void live_sess_continue_ai_with_lease_owner(uint64_t gen)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_role == VIEW_STANDBY ||
        g_live.view_close != VIEW_OPEN ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_resources &= ~LIVE_ACCESS;
    g_live.fg_resources &= ~LIVE_RTC;
    live_sess_clear_ai_protocol_locked();
    live_view_set_ai_generation_locked(gen);
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_ai_elapsed_s_locked(0U);
    live_view_set_no_memory_locked(0U);
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();

    XIAOTAI_LOGI(LIVE_TAG, "ai start: gen=%llu rtc_gen=%llu cloud=%u", (unsigned long long)gen,
                 (unsigned long long)rtc_gen, has_cloud ? 1U : 0U);

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
#endif
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai media start failed: gen=%llu rtc_gen=%llu status=%d",
                     (unsigned long long)gen, (unsigned long long)rtc_gen, (int)mst);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_sess_clear_ai_protocol_locked();
        if (mst == XIAOTAI_MEDIA_NO_MEMORY) live_view_set_no_memory_locked(1U);
        live_view_count_last_failures_locked();
        live_publish_locked();
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    if (has_cloud) {
        live_lock_acquire();
        const uint32_t conn_timeout =
            g_live.ai_connect_timeout_ms ? g_live.ai_connect_timeout_ms : LIVE_AI_CONNECT_TIMEOUT_MS;
        live_lock_release();

        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(conn_timeout, on_ai_connect_timeout, (void *)(uintptr_t)(uint32_t)rtc_gen, &tid);
        if (terr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(gen, rtc_gen, "connect_timer", terr, false);
            return;
        }
        bool armed = false;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == gen &&
            g_live.fg_rtc_gen == rtc_gen &&
            live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            g_live.ai_connect_timer_id = tid;
            g_live.ai_connect_timer_gen = rtc_gen;
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_CONNECT,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .cs = cs,
            .cops = cops,
        };
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(gen, rtc_gen, "async_connect_enqueue", qerr, false);
        }
    } else {
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == gen) {
            g_live.ai_phase = AI_LISTENING;
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
            live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
            g_live.ai_start_us = xiaotai_time_us();
            live_view_count_rounds_locked();
            live_publish_locked();
        }
        live_lock_release();
    }
}

void live_sess_start_ai_owner(void)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
        (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE && live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
    const xiaotai_lease_request_t ai_req = {
        .name = "ai",
        .generation = gen,
        .resources = mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t lerr = xiaotai_lease_request(&ai_req, &key);
    if (lerr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai lease request failed: gen=%llu err=%d", (unsigned long long)gen, (int)lerr);
        live_lock_acquire();
        live_view_count_last_failures_locked();
        live_publish_locked();
        live_lock_release();
        return;
    }
    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK) return;

    if (lsnap.held == mask && lsnap.pending == 0U) {
        live_lock_acquire();
        g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.fg_lease_draining_rtc_gen = 0U;
        live_lock_release();
        live_sess_continue_ai_with_lease_owner(gen);
        return;
    }

    live_lock_acquire();
    g_live.pending_fg = (live_pending_fg_t){
        .kind = LIVE_PENDING_FG_AI,
        .lease = {.key = key, .mask = mask, .active = true, .granted = false},
        .biz_gen = gen,
    };
    live_publish_locked();
    live_lock_release();
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* The desk owner is the only thread allowed to cancel a turn or retire
 * the foreground session. In particular, never send a new command after
 * end_session. At that point a local cut completes the pending close. */
void live_local_interrupt_owner(uint64_t generation)
{
    if (!live_sess_enter_operation()) return;
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = generation,
                           .word = XIAOTAI_AI_WIRE_COMMAND, .interrupt = true};
    live_lock_acquire();
    bool valid = generation && live_snap_locked()->ai.generation == generation &&
                 live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai_phase >= AI_LISTENING &&
                 g_live.ai_transfer != AI_REPLY && g_live.fg_rtc_gen && !g_live.ai_io_stopping;
    const bool ending = valid && g_live.ai_drain_deadline;
    if (valid) {
        op.rtc_gen = g_live.fg_rtc_gen;
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
        op.payload_len = g_live.ai_interrupt_size;
        memcpy(op.payload, g_live.ai_interrupt_packet, op.payload_len);
        live_view_clear_caption_locked();
        g_live.ai_phase = ending ? AI_LISTENING : ai_next(g_live.ai_phase, AI_INTERRUPT);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        live_publish_locked();
    }
    live_lock_release();
    if (valid) {
        const xiaotai_live_media_ops_t *media = live_media_ops();
        if (media->flush_playback) (void)media->flush_playback(op.rtc_gen);
        if (ending) {
            (void)live_sess_teardown_fg_activity_owner();
        } else {
            xiaotai_err_t err = op.cs && op.cops.rtc_send_command && op.payload_len
                ? live_sess_enqueue_ai_io(&op) : XIAOTAI_ERR_INVALID_STATE;
            if (err) live_sess_fail_ai_session_owner(generation, op.rtc_gen, "interrupt", err, true);
        }
    }
    xiaotai_live_wipe(&op, sizeof op);
    live_sess_leave_operation();
}

void live_local_finish_ai_owner(void)
{
    live_lock_acquire();
    const int64_t deadline = g_live.ai_drain_deadline;
    const uint64_t rtc = g_live.fg_rtc_gen;
    const bool active = deadline && rtc && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                        g_live.ai_transfer != AI_REPLY && !g_live.ai_io_stopping;
    live_lock_release();
    if (!active || !live_sess_enter_operation()) return;
    const xiaotai_live_media_ops_t *media = live_media_ops();
    bool drained = false;
    uint64_t completed = 0;
    xiaotai_media_status_t rc = media->progress ? media->progress(rtc, true, &drained, &completed)
                                               : XIAOTAI_MEDIA_UNSUPPORTED;
    if (drained || (rc != XIAOTAI_MEDIA_OK && rc != XIAOTAI_MEDIA_BUSY) || xiaotai_time_us() >= deadline) {
        live_lock_acquire();
        bool same = g_live.fg_rtc_gen == rtc && g_live.ai_drain_deadline == deadline &&
                    live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai_transfer != AI_REPLY;
        live_lock_release();
        if (same) (void)live_sess_teardown_fg_activity_owner();
    }
    live_sess_leave_operation();
}
#endif

void live_sess_ai_submit_action_owner(uint64_t generation)
{
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool ready = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
        live_snap_locked()->ai.generation == generation &&
        g_live.ai_phase >= AI_LISTENING) {
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        ready = true;
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_THINKING);
        live_publish_locked();
    }
    live_lock_release();
    if (!ready) {
        live_diag_count_stale();
        return;
    }
    if (rtc_gen != 0U && cs && cops.rtc_send_command) {
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_SEND_CMD,
            .biz_gen = biz_gen,
            .rtc_gen = rtc_gen,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = sizeof(XIAOTAI_AI_WIRE_SUBMIT) - 1U,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, XIAOTAI_AI_WIRE_SUBMIT, op.payload_len);
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "ai submit_speech enqueue failed: gen=%llu err=%d",
                         (unsigned long long)biz_gen, (int)qerr);
        }
    }
}

void live_sess_ai_stop_action_owner(uint64_t generation)
{
    bool match = false;
    bool send_end = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    live_lock_acquire();
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE && live_snap_locked()->ai.generation == generation) {
        match = true;
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        send_end = g_live.ai_phase >= AI_LISTENING && rtc_gen != 0U && g_live.has_cloud_ops && cs != NULL &&
                   cops.rtc_send_command != NULL;
        if (send_end) {
            g_live.fg_rtc_gen = 0U;
            g_live.fg_resources &= ~LIVE_RTC;
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
            live_view_set_ai_elapsed_s_locked(0U);
            g_live.ai_start_us = 0;
            g_live.fg_resources &= ~LIVE_ACCESS;
            live_sess_clear_ai_protocol_locked();
            live_sess_clear_ai_handoff_locked();
            live_publish_locked();
        } else {
            live_sess_clear_ai_handoff_locked();
        }
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    XIAOTAI_LOGI(LIVE_TAG, "ai stop: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                 (unsigned long long)rtc_gen);
    if (send_end) {
        (void)live_sess_stop_pump_if_running(rtc_gen);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        bool hold_lease_for_drain = false;
        live_lock_acquire();
        if (rtc_gen != 0U && !g_live.ai_io_stopping) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.ai_end_stop_rtc_gen = rtc_gen;
            if (g_live.fg_lease.active) {
                g_live.fg_lease_draining_rtc_gen = rtc_gen;
                hold_lease_for_drain = true;
            }
        }
        live_lock_release();
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_END_AND_STOP,
            .biz_gen = biz_gen,
            .rtc_gen = rtc_gen,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = sizeof(XIAOTAI_AI_WIRE_END_SESSION) - 1U,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, XIAOTAI_AI_WIRE_END_SESSION, op.payload_len);
        if (live_sess_enqueue_ai_io(&op) == XIAOTAI_OK) {
            if (rtc_gen != 0U) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        } else {
            live_lock_acquire();
            if (g_live.ai_end_stop_rtc_gen == rtc_gen) g_live.ai_end_stop_rtc_gen = 0U;
            if (rtc_gen != 0U && (g_live.ai_worker & AI_RUNNING)) {
                g_live.ai_cancel_drain_rtc_gen = rtc_gen;
            }
            live_lock_release();
            const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(rtc_gen);
            hold_lease_for_drain = false;
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                if (g_live.fg_lease.active && !g_live.ai_io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.fg_lease_draining_rtc_gen == rtc_gen) g_live.fg_lease_draining_rtc_gen = 0U;
                if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            live_lock_release();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        }
        if (!hold_lease_for_drain) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
    } else {
        (void)live_sess_teardown_fg_activity_owner();
    }
}

/* ------------------------------------------- AI RTC events & signaling */

bool live_sess_ai_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
          g_live.fg_rtc_gen != 0U &&
          g_live.fg_rtc_gen == ev->generation)) {
        return false;
    }
    const uint64_t biz_gen = live_snap_locked()->ai.generation;
    const uint8_t ai_state = live_snap_locked()->ai.state;
    const bool has_acc = (g_live.fg_resources & LIVE_ACCESS);
    const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    char device_id[65];
    char role_id[65];
    memcpy(device_id, g_live.device_id, sizeof device_id);
    memcpy(role_id, g_live.ai_role_id, sizeof role_id);
    const uint32_t hs_timeout =
        g_live.ai_handshake_timeout_ms ? g_live.ai_handshake_timeout_ms : LIVE_AI_HANDSHAKE_TIMEOUT_MS;
    live_lock_release();

    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (cs && cops.rtc_connect) {
            cerr = has_acc && live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
                       ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
        }
        if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, cerr)) return true;
        if (cerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_connect", cerr, true);
        }
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (ai_state != XIAOTAI_UI_SESSION_CONNECTING) {
            return true;
        }
        if (!cs || !cops.rtc_send_command) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported",
                                  XIAOTAI_ERR_NOT_SUPPORTED, true);
            return true;
        }
        char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX];
        format_ai_request_id(ev->generation, req_id);
        char req_buf[XIAOTAI_AI_WIRE_REQUEST_MAX];
        size_t req_len = 0U;
        const xiaotai_err_t werr =
            xiaotai_ai_wire_start(req_buf, sizeof req_buf, req_id, device_id, role_id, &req_len);
        if (werr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_encode", werr, true);
            return true;
        }
        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(hs_timeout, on_ai_handshake_timeout,
                                (void *)(uintptr_t)(uint32_t)ev->generation, &tid);
        if (terr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_timer", terr, true);
            return true;
        }
        bool armed = false;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen &&
            g_live.fg_rtc_gen == ev->generation &&
            live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            live_sess_cancel_ai_handshake_timer_locked();
            g_live.ai_handshake_timer_id = tid;
            g_live.ai_handshake_timer_gen = ev->generation;
            memcpy(g_live.ai_request_id, req_id, sizeof g_live.ai_request_id);
            g_live.ai_phase = ai_next(g_live.ai_phase, AI_SEND);
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return true;
        }
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDSHAKE,
            .biz_gen = biz_gen,
            .rtc_gen = ev->generation,
            .word = XIAOTAI_AI_WIRE_COMMAND,
            .payload_len = req_len,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.payload, req_buf, req_len);
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_enqueue", qerr, true);
        }
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
               ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        if (ai_state == XIAOTAI_UI_SESSION_ENDING) {
            /* Record that the remote RTC is dead so a reply-send failure
             * during ENDING never bounces the dead AI session back to ACTIVE! */
            live_lock_acquire();
            if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                live_snap_locked()->ai.generation == biz_gen &&
                g_live.fg_rtc_gen == ev->generation) {
                g_live.ai_handoff_remote_ended = true;
            }
            live_lock_release();
            return true;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED && ev->result == XIAOTAI_OK &&
            ai_state == XIAOTAI_UI_SESSION_ACTIVE) {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc closed normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            (void)live_sess_teardown_fg_activity_owner();
            return true;
        }
        if (ev->result != XIAOTAI_OK || ai_state == XIAOTAI_UI_SESSION_CONNECTING) {
            const xiaotai_err_t rerr = ev->result != XIAOTAI_OK ? ev->result : XIAOTAI_FAIL;
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_ended", rerr, true);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc ended normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            (void)live_sess_teardown_fg_activity_owner();
        }
    }
    return true;
}
