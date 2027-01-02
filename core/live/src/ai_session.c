// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/port/log.h"

void live_sess_cancel_ai_connect_timer_locked(void)
{
    if (g_live.ai.connect_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai.connect_timer_id);
        g_live.ai.connect_timer_id = 0U;
    }
    g_live.ai.connect_timer_gen = 0U;
}

void live_sess_cancel_ai_handshake_timer_locked(void)
{
    if (g_live.ai.handshake_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai.handshake_timer_id);
        g_live.ai.handshake_timer_id = 0U;
    }
    g_live.ai.handshake_timer_gen = 0U;
}

void live_sess_clear_ai_handoff_locked(void)
{
    const bool draining = g_live.ai.transfer == AI_DRAIN;
    g_live.ai.transfer = AI_FREE;
    g_live.ai.reply = AI_EMPTY;
    g_live.ai.handoff_reply_failed = false;
    g_live.ai.handoff_remote_ended = false;
    g_live.ai.handoff_cancel_biz_gen = 0U;
    g_live.ai.handoff_remote_end_rtc_gen = 0U;
    xiaotai_live_wipe(&g_live.ai.handoff, sizeof g_live.ai.handoff);
    if (draining) live_publish_locked(); /* Reopen dial actions even if the target was cancelled. */
}

void live_sess_clear_ai_handoff_target_locked(void)
{
    live_ai_domain_t *ai = &g_live.ai;
    ai->target = AI_EMPTY;
    ai->handoff_target_kind = LIVE_AI_HANDOFF_NONE;
    ai->handoff_target_biz_gen = 0U;
    ai->handoff_target_rtc_gen = 0U;
    ai->handoff_target_online_gen = 0U;
    ai->handoff_target_err = XIAOTAI_OK;
    ai->handoff_target_stage = NULL;
    ai->handoff_target_pending_room_id[0] = '\0';
    xiaotai_live_wipe(ai->handoff_target_call_room, sizeof ai->handoff_target_call_room);
    xiaotai_live_wipe(&ai->handoff_target_room, sizeof ai->handoff_target_room);
    xiaotai_live_wipe(&ai->handoff_target_access_ref, sizeof ai->handoff_target_access_ref);
}

void live_sess_clear_ai_protocol_locked(void)
{
    live_opening_reset_locked();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    g_live.ai.role_id[0] = '\0';
    g_live.ai.request_id[0] = '\0';
    (void)ai_step(&g_live.ai.phase, AI_RELEASE);
    live_view_clear_caption_locked();
    g_live.ai.round_started = false;
    g_live.ai.drain_deadline = 0;
    xiaotai_live_wipe(&g_live.ai.interrupt, sizeof g_live.ai.interrupt);
    g_live.ai.failure = AI_FAIL_NONE;
    g_live.ai.fail_biz_gen = 0U;
    g_live.ai.fail_rtc_gen = 0U;
    g_live.ai.fail_stage = NULL;
    g_live.ai.fail_err = XIAOTAI_OK;
    live_view_set_ai_phase_locked(XIAOTAI_UI_AI_IDLE);
    live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
    live_view_set_ai_level_locked(0U);
}

#if XIAOTAI_FEATURE_AI_TALK
static void format_ai_request_id(uint64_t rtc_gen, char out[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = ((uint64_t)xiaotai_time_us() << 16) ^ (rtc_gen * UINT64_C(0x9E3779B97F4A7C15));
    if (x == 0U) x = rtc_gen ? rtc_gen : 1U;
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(x >> ((15U - i) * 4U)) & 0xFU];
    }
    out[16] = '\0';
}

static bool ai_start_blocked_locked(bool lease_granted)
{
    if (g_live.ai.io_stopping) return true;
    const xiaotai_ui_snapshot_t *snap = live_snap_locked();
    const bool conflict = lease_granted
        ? snap->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN
        : g_live.pending_fg.lease.active || g_live.call.pending_dial.active;
    if (live_sess_ai_offline_locked()) {
        live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_OFFLINE);
    } else if (conflict || live_sess_system_busy_locked() || snap->mic_muted ||
               snap->ai.state != XIAOTAI_UI_SESSION_IDLE || snap->room.state != XIAOTAI_UI_SESSION_IDLE ||
               (snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
    } else {
        return false;
    }
    return true;
}

xiaotai_ui_ai_start_error_t live_sess_ai_media_error(xiaotai_media_status_t status)
{
    switch (status) {
    case XIAOTAI_MEDIA_NO_MEMORY: return XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    case XIAOTAI_MEDIA_BUSY: return XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    case XIAOTAI_MEDIA_TIMEOUT: return XIAOTAI_UI_AI_START_ERROR_TIMEOUT;
    default: return XIAOTAI_UI_AI_START_ERROR_MEDIA;
    }
}

static xiaotai_ui_ai_start_error_t start_error_locked(xiaotai_err_t err, xiaotai_ui_ai_start_error_t fallback)
{
    if (err == XIAOTAI_ERR_NO_MEM) return XIAOTAI_UI_AI_START_ERROR_NO_MEMORY;
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_UI_AI_START_ERROR_TIMEOUT;
    if (err == XIAOTAI_ERR_BUSY) return XIAOTAI_UI_AI_START_ERROR_RESOURCE;
    if (fallback == XIAOTAI_UI_AI_START_ERROR_CONNECT && live_sess_ai_offline_locked())
        return XIAOTAI_UI_AI_START_ERROR_OFFLINE;
    return fallback;
}

void live_sess_fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                     bool stop_rtc, xiaotai_ui_ai_start_error_t fallback)
{
    bool matched = false;
    bool rtc_started = false;
    xiaotai_ui_ai_start_error_t start_error = XIAOTAI_UI_AI_START_ERROR_NONE;
    bool net_connected = false;
    bool cloud_online = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
        live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            start_error = start_error_locked(err, fallback);
            net_connected = g_live.net_connected;
            cloud_online = g_live.cloud_online;
            live_view_ai_start_error_locked(start_error);
        }
        live_sess_hold_final_audio_locked(rtc_gen);
        matched = true;
        rtc_started = g_live.fg_rtc_started;
        if (stop_rtc && rtc_gen != 0U && rtc_started && worker_live(g_live.ai.worker)) {
            g_live.ai.cancel_drain_rtc_gen = rtc_gen;
        }
        g_live.fg_rtc_gen = 0U;
        g_live.fg_rtc_started = false;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_view_set_ai_elapsed_s_locked(0U);
        g_live.ai.start_us = 0;
        g_live.fg_has_access = false;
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

    if (start_error != XIAOTAI_UI_AI_START_ERROR_NONE) {
        XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d "
                     "ai_start_error=%u net_connected=%d cloud_online=%d",
                     stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                     (int)err, (unsigned)start_error, net_connected, cloud_online);
    } else {
        XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d",
                     stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)err);
    }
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
                if (g_live.fg_lease.active && !g_live.ai.io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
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
#endif

void live_sess_flush_pending_ai_fail_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    bool has_fail = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    const char *stage = NULL;
    xiaotai_err_t err = XIAOTAI_OK;
    bool stop_rtc = false;

    live_lock_acquire();
    if (g_live.ai.failure != AI_FAIL_NONE) {
        has_fail = true;
        biz_gen = g_live.ai.fail_biz_gen;
        rtc_gen = g_live.ai.fail_rtc_gen;
        stage = g_live.ai.fail_stage;
        err = g_live.ai.fail_err;
        stop_rtc = g_live.ai.failure == AI_FAIL_STOP_RTC;
        g_live.ai.failure = AI_FAIL_NONE;
        g_live.ai.fail_biz_gen = 0U;
        g_live.ai.fail_rtc_gen = 0U;
        g_live.ai.fail_stage = NULL;
        g_live.ai.fail_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (has_fail) {
        live_sess_fail_ai_session_owner(biz_gen, rtc_gen, stage, err, stop_rtc, XIAOTAI_UI_AI_START_ERROR_CONNECT);
    }

    /* Owner safety net: if an earlier off-owner drain handoff hit a full
     * xiaotai_run queue, arm the 80ms drain retry timer here on owner. */
    live_sess_arm_drain_retry_owner();
#endif
}

/* ------------------------------------------- AI timers & lifecycle */

#if XIAOTAI_FEATURE_AI_TALK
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
        g_live.ai.connect_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        ai_timeout_due(g_live.ai.phase, AI_CONNECTING)) {
        g_live.ai.connect_timer_id = 0U;
        g_live.ai.connect_timer_gen = 0U;
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        rtc_started = g_live.fg_rtc_started;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "connect_timeout", XIAOTAI_ERR_TIMEOUT, rtc_started,
                                    XIAOTAI_UI_AI_START_ERROR_TIMEOUT);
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
        g_live.ai.handshake_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        ai_timeout_due(g_live.ai.phase, AI_WAIT_ACK)) {
        g_live.ai.handshake_timer_id = 0U;
        g_live.ai.handshake_timer_gen = 0U;
        biz_gen = live_snap_locked()->ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "start_session_timeout", XIAOTAI_ERR_TIMEOUT, true,
                                    XIAOTAI_UI_AI_START_ERROR_TIMEOUT);
}
#endif

void live_sess_continue_ai_with_lease_owner(uint64_t gen)
{
#if XIAOTAI_FEATURE_AI_TALK
    live_lock_acquire();
    if (ai_start_blocked_locked(true)) {
        const unsigned reason = live_snap_locked()->ai_start_error;
        live_publish_locked();
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai start blocked after lease: gen=%llu reason=%u", (unsigned long long)gen, reason);
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_has_access = false;
    g_live.fg_rtc_started = false;
    live_sess_clear_ai_protocol_locked();
    live_view_set_ai_generation_locked(gen);
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_CONNECTING);
    live_view_set_ai_elapsed_s_locked(0U);
    live_view_set_no_memory_locked(0U);
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const uint64_t online_gen = g_live.online_gen;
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
    live_ring_stop_owner();
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
    mst = mops->prepare_audio ? mops->prepare_audio(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST,
                                                    XIAOTAI_H264_LIVE, formats) : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
#endif
    const bool prepared = mst == XIAOTAI_MEDIA_OK;
    if (prepared) {
        live_lock_acquire();
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (!prepared || mst == XIAOTAI_MEDIA_OK) live_ring_start_owner();
    if (mst != XIAOTAI_MEDIA_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai media start failed: gen=%llu rtc_gen=%llu status=%d",
                     (unsigned long long)gen, (unsigned long long)rtc_gen, (int)mst);
        (void)live_sess_stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_sess_clear_ai_protocol_locked();
        if (mst == XIAOTAI_MEDIA_NO_MEMORY) live_view_set_no_memory_locked(1U);
        live_view_ai_start_error_locked(live_sess_ai_media_error(mst));
        live_view_count_last_failures_locked();
        live_publish_locked();
        live_lock_release();
        live_sess_lease_release_owner(&g_live.fg_lease);
        return;
    }

    if (has_cloud) {
        live_lock_acquire();
        const uint32_t conn_timeout =
            g_live.ai.connect_timeout_ms ? g_live.ai.connect_timeout_ms : LIVE_AI_CONNECT_TIMEOUT_MS;
        live_lock_release();

        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(conn_timeout, on_ai_connect_timeout, (void *)(uintptr_t)(uint32_t)rtc_gen, &tid);
        if (terr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(gen, rtc_gen, "connect_timer", terr, false, XIAOTAI_UI_AI_START_ERROR_OTHER);
            return;
        }
        bool armed = false;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == gen &&
            g_live.fg_rtc_gen == rtc_gen &&
            live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            g_live.ai.connect_timer_id = tid;
            g_live.ai.connect_timer_gen = rtc_gen;
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_CONNECT,
            .online_gen = online_gen,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .cs = cs,
            .cops = cops,
        };
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(gen, rtc_gen, "async_connect_enqueue", qerr, false,
                                            XIAOTAI_UI_AI_START_ERROR_OTHER);
        }
    } else {
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == gen) {
            (void)ai_step(&g_live.ai.phase, AI_LOCAL_START);
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
            live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
            g_live.ai.start_us = xiaotai_time_us();
            live_view_count_rounds_locked();
            live_publish_locked();
        }
        live_lock_release();
    }
#else
    (void)gen;
#endif
}

void live_sess_start_ai_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    live_lock_acquire();
    /* Voice wake enters here directly. Queued starts may follow another
     * attempt whose failure was published after admission. */
    live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_NONE);
    if (g_live.ai.transfer == AI_DRAIN) live_sess_clear_ai_handoff_locked();
    if (ai_start_blocked_locked(false)) {
        const unsigned reason = live_snap_locked()->ai_start_error;
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai start blocked: reason=%u", reason);
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    /* Include lease wait. Activation replaces this with the UI elapsed origin. */
    g_live.ai.start_us = xiaotai_time_us();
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
    xiaotai_lease_snapshot_t lsnap = {0};
    xiaotai_err_t lerr = xiaotai_lease_request(&ai_req, &key);
    if (!lerr) lerr = xiaotai_lease_snapshot(key, &lsnap);
    if (lerr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai lease request failed: gen=%llu err=%d", (unsigned long long)gen, (int)lerr);
        live_lock_acquire();
        live_view_ai_start_error_locked(start_error_locked(lerr, XIAOTAI_UI_AI_START_ERROR_OTHER));
        live_view_count_last_failures_locked();
        live_publish_locked();
        live_lock_release();
        if (key.id) {
            live_lease_t lease = {.key = key, .active = true};
            live_sess_lease_release_owner(&lease);
        }
        return;
    }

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
#endif
}

bool live_sess_ai_can_interrupt_locked(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    return live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && ai_handshake_complete(g_live.ai.phase) &&
           g_live.ai.interrupt.size && (g_live.ai.phase != AI_CUT || g_live.ai.drain_deadline) &&
           g_live.ai.transfer != AI_REPLY && !g_live.ai.io_stopping && g_live.fg_rtc_gen;
#else
    return false;
#endif
}

/* The owner holds the session operation. A cut after remote end completes
 * the pending close without sending another command. */
#if XIAOTAI_FEATURE_AI_TALK
void live_sess_ai_interrupt_action_owner(uint64_t generation)
{
    const int64_t trigger = xiaotai_time_us();
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_INTERRUPT, .biz_gen = generation};
    live_lock_acquire();
    const bool valid = generation && live_snap_locked()->ai.generation == generation &&
                       live_sess_ai_can_interrupt_locked();
    const bool ending = valid && g_live.ai.drain_deadline;
    if (valid) {
        op.rtc_gen = g_live.fg_rtc_gen;
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
        op.packet = g_live.ai.interrupt;
        live_view_clear_caption_locked();
        (void)ai_step(&g_live.ai.phase, ending ? AI_LOCAL_FINISH : AI_INTERRUPT);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        live_publish_locked();
    }
    live_lock_release();
    if (valid) {
        const xiaotai_live_media_ops_t *media = live_media_ops();
        const xiaotai_media_status_t status = media->flush_playback
            ? media->flush_playback(op.rtc_gen) : XIAOTAI_MEDIA_UNSUPPORTED;
        live_diag_ai_interrupt(op.rtc_gen, "button", trigger, status);
        if (!ending && !live_opening_owner(op.rtc_gen, OPEN_CUT)) {
            xiaotai_live_wipe(&op, sizeof op);
            return;
        }
        if (ending) {
            (void)live_sess_teardown_fg_activity_owner();
        } else {
            xiaotai_err_t err = op.cs && op.cops.rtc_send_command && op.packet.size
                ? live_sess_enqueue_ai_io(&op) : XIAOTAI_ERR_INVALID_STATE;
            if (err) live_sess_fail_ai_session_owner(generation, op.rtc_gen, "interrupt", err, true,
                                                     XIAOTAI_UI_AI_START_ERROR_OTHER);
        }
    }
    xiaotai_live_wipe(&op, sizeof op);
}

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
        ai_handshake_complete(g_live.ai.phase)) {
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
            .cs = cs,
            .cops = cops,
        };
        xiaotai_err_t qerr = xiaotai_cloud_ai_submit(&op.packet);
        if (qerr == XIAOTAI_OK) qerr = live_sess_enqueue_ai_io(&op);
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
        send_end = ai_handshake_complete(g_live.ai.phase) && rtc_gen != 0U && g_live.has_cloud_ops && cs != NULL &&
                   cops.rtc_send_command != NULL;
        live_sess_hold_final_audio_locked(rtc_gen);
        if (send_end) {
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
            live_view_set_ai_elapsed_s_locked(0U);
            g_live.ai.start_us = 0;
            g_live.fg_has_access = false;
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
        if (rtc_gen != 0U && !g_live.ai.io_stopping) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.ai.end_stop_rtc_gen = rtc_gen;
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
            .cs = cs,
            .cops = cops,
        };
        if (xiaotai_cloud_ai_end(&op.packet) == XIAOTAI_OK && live_sess_enqueue_ai_io(&op) == XIAOTAI_OK) {
            if (rtc_gen != 0U) {
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        } else {
            live_lock_acquire();
            if (g_live.ai.end_stop_rtc_gen == rtc_gen) g_live.ai.end_stop_rtc_gen = 0U;
            if (rtc_gen != 0U && worker_live(g_live.ai.worker)) {
                g_live.ai.cancel_drain_rtc_gen = rtc_gen;
            }
            live_lock_release();
            const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(rtc_gen);
            hold_lease_for_drain = false;
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                if (g_live.fg_lease.active && !g_live.ai.io_stopping) {
                    g_live.fg_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    live_sess_cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.fg_lease_draining_rtc_gen == rtc_gen) g_live.fg_lease_draining_rtc_gen = 0U;
                if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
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
    const bool has_acc = g_live.fg_has_access;
    const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    char device_id[65];
    char role_id[65];
    memcpy(device_id, g_live.device_id, sizeof device_id);
    memcpy(role_id, g_live.ai.role_id, sizeof role_id);
    const uint32_t hs_timeout =
        g_live.ai.handshake_timeout_ms ? g_live.ai.handshake_timeout_ms : LIVE_AI_HANDSHAKE_TIMEOUT_MS;
    live_lock_release();

    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (cs && cops.rtc_connect) {
            cerr = has_acc && live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
                       ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
        }
        if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, cerr)) return true;
        if (cerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_connect", cerr, true,
                                            XIAOTAI_UI_AI_START_ERROR_CONNECT);
        }
    } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (ai_state != XIAOTAI_UI_SESSION_CONNECTING) {
            return true;
        }
        if (!cs || !cops.rtc_send_command) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported",
                                            XIAOTAI_ERR_NOT_SUPPORTED, true, XIAOTAI_UI_AI_START_ERROR_OTHER);
            return true;
        }
        char req_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX];
        format_ai_request_id(ev->generation, req_id);
        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDSHAKE,
            .biz_gen = biz_gen,
            .rtc_gen = ev->generation,
            .cs = cs,
            .cops = cops,
        };
        const xiaotai_err_t werr =
            xiaotai_cloud_ai_start(req_id, device_id, role_id, LIVE_AI_AUDIO_MODE, &op.packet);
        if (werr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_encode", werr, true,
                                            XIAOTAI_UI_AI_START_ERROR_OTHER);
            return true;
        }
        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(hs_timeout, on_ai_handshake_timeout,
                                (void *)(uintptr_t)(uint32_t)ev->generation, &tid);
        if (terr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_timer", terr, true,
                                            XIAOTAI_UI_AI_START_ERROR_OTHER);
            return true;
        }
        bool armed = false;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen &&
            g_live.fg_rtc_gen == ev->generation &&
            live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            live_sess_cancel_ai_connect_timer_locked();
            live_sess_cancel_ai_handshake_timer_locked();
            g_live.ai.handshake_timer_id = tid;
            g_live.ai.handshake_timer_gen = ev->generation;
            memcpy(g_live.ai.request_id, req_id, sizeof g_live.ai.request_id);
            (void)ai_step(&g_live.ai.phase, AI_SEND);
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return true;
        }
        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_enqueue", qerr, true,
                                            XIAOTAI_UI_AI_START_ERROR_OTHER);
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
                g_live.ai.handoff_remote_ended = true;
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
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "rtc_ended", rerr, true,
                                            XIAOTAI_UI_AI_START_ERROR_CONNECT);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "ai rtc ended normally: gen=%llu rtc_gen=%llu",
                         (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            (void)live_sess_teardown_fg_activity_owner();
        }
    }
    return true;
}
#endif
