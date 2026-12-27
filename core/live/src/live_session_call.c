// SPDX-License-Identifier: MIT
/* RTC subscription, media startup and peer confirmation. */
#include "call_internal.h"

#include <string.h>
#include "xiaotai/json.h"
#include "xiaotai/port/log.h"
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#include "local.h"
#endif

static void rollback_call_media_failure_owner(uint64_t biz_gen, uint64_t rtc_gen,
                                              xiaotai_media_status_t original_media_status,
                                              xiaotai_err_t pump_start_err)
{
    /* #144: NEVER commit TALKING. Keep media_ready false, roll back safely,
     * and record every cleanup/shutdown error independently without masking
     * the original failure. */
    const xiaotai_err_t pump_cleanup =
        (pump_start_err != XIAOTAI_OK) ? pump_start_err : live_sess_stop_pump_if_running(rtc_gen);
    const xiaotai_media_status_t media_cleanup = live_sess_stop_media_for_gen(rtc_gen);
    const xiaotai_err_t cloud_cleanup = live_sess_stop_cloud_rtc(rtc_gen);

    live_diag_record_media_failure(biz_gen, original_media_status, media_cleanup, cloud_cleanup, pump_cleanup);

    live_lock_acquire();
    if (cloud_cleanup == XIAOTAI_ERR_BUSY && rtc_gen != 0U) {
        g_live.draining_rtc_gen = rtc_gen;
        if (g_live.call.lease.active && !g_live.ai_io_stopping) {
            g_live.call.lease_draining_rtc_gen = rtc_gen;
        }
    }
    if (live_snap_locked()->call.generation == biz_gen && live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        live_view_set_call_media_ready_locked(0U);
        live_view_set_no_memory_locked(original_media_status == XIAOTAI_MEDIA_NO_MEMORY || pump_start_err == XIAOTAI_ERR_NO_MEM);
    }
    live_lock_release();
    live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_MEDIA_FAILED, false);
    if (cloud_cleanup == XIAOTAI_ERR_BUSY && rtc_gen != 0U) {
        live_sess_arm_rtc_drain_retry_owner(rtc_gen);
    }
}

static void try_commit_talking_owner(uint64_t gen);

static void confirm_timeout(void *ctx)
{
    live_lock_acquire();
    uint64_t gen = live_snap_locked()->call.generation;
    bool match = g_live.call.confirm_timer_id && (uintptr_t)gen == (uintptr_t)ctx;
    if (match) {
        g_live.call.confirm_timer_id = 0;
        g_live.call.peer = CALL_PEER_CONFIRMED;
    }
    live_lock_release();
    if (match) try_commit_talking_owner(gen);
}

/* The callee confirms only after subscription. Older peers may omit the
 * confirmation, but the caller must still have both P2P and cloud answer. */
static void subscribe_call_owner(uint64_t gen)
{
    live_lock_acquire();
    bool incoming = live_snap_locked()->call.incoming;
    if (g_live.ai_io_stopping || live_snap_locked()->call.generation != gen ||
        !live_snap_locked()->call.cloud_connected || g_live.call.subscription != CALL_SUB_IDLE ||
        (!incoming && g_live.call.peer == CALL_PEER_WAITING)) {
        live_lock_release();
        return;
    }
    if (live_snap_locked()->call_is_wechat && g_live.call.peer != CALL_PEER_CONFIRMED) {
        live_lock_release();
        return;
    }
    if (!live_snap_locked()->call_is_wechat && !incoming && g_live.call.peer != CALL_PEER_CONFIRMED) {
        uint32_t timer = g_live.call.confirm_timer_id;
        live_lock_release();
        if (timer) return;
        if (xiaotai_timer_start(CALL_SETTLE_MS, confirm_timeout, (void *)(uintptr_t)gen, &timer)) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        live_lock_acquire();
        g_live.call.confirm_timer_id = timer;
        live_lock_release();
        return;
    }
    g_live.call.subscription = CALL_SUB_PENDING;
    live_ai_io_op_t op = {.kind = LIVE_CALL_SUBSCRIBE, .biz_gen = gen, .rtc_gen = g_live.call.rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = CALL_COMMAND};
    xiaotai_err_t err = XIAOTAI_OK;
    op.wechat = live_snap_locked()->call_is_wechat;
    op.subscribe_video = g_live.call.down != 0;
    if (incoming && !op.wechat) {
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, (char *)op.payload, sizeof op.payload);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "room_id", g_live.call_room);
        xiaotai_json_object_end(&w);
        err = xiaotai_json_writer_end(&w, &op.payload_len);
    }
    live_lock_release();
    if (err || live_sess_enqueue_ai_io(&op)) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
}

static void try_commit_talking_owner(uint64_t gen)
{
    bool ready = false;
    bool expired = false;
    bool video = false;
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (live_snap_locked()->call.generation == gen &&
        (live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING || live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING)) {
        if (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us)) {
            expired = true;
        } else if (live_snap_locked()->call.previous_released == 1U &&
                   live_snap_locked()->call.cloud_connected == 1U &&
                   live_snap_locked()->call.media_ready == 1U) {
            ready = true;
            video = (live_snap_locked()->call.video != 0U) || (g_live.call.down != 0U);
            rtc_gen = g_live.call.rtc_gen;
        }
    }
    const bool wechat = live_snap_locked()->call_is_wechat;
    bool needs_subscription = g_live.call.subscription != CALL_SUB_ACTIVE;
    live_lock_release();
    if (expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_subscription) {
        subscribe_call_owner(gen);
        return;
    }
    if (!ready) return;

    const xiaotai_err_t pump_err = live_sess_busy_can_run(LIVE_BUSY_PUMP, rtc_gen)
        ? live_sess_start_pump_for_gen(rtc_gen, wechat ? 0 : LIVE_AUDIO_STREAM_CALL,
                                       wechat && video ? 1 : LIVE_VIDEO_STREAM_NONE)
        : XIAOTAI_ERR_INVALID_STATE;
    if (live_sess_busy_later_owner(LIVE_BUSY_PUMP, rtc_gen, pump_err)) return;
    if (pump_err != XIAOTAI_OK) {
        rollback_call_media_failure_owner(gen, rtc_gen, XIAOTAI_MEDIA_IO, pump_err);
        return;
    }

    bool expired_after_pump = false;
    live_lock_acquire();
    if (live_snap_locked()->call.generation == gen &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING &&
        g_live.call.rtc_gen == rtc_gen) {
        if (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us)) {
            expired_after_pump = true;
        } else if (live_snap_locked()->call.previous_released == 1U &&
                   live_snap_locked()->call.cloud_connected == 1U &&
                   live_snap_locked()->call.media_ready == 1U &&
                   live_view_call_step_locked(CALL_MEDIA_READY)) {
            live_sess_cancel_call_timers_locked();
            live_view_set_call_ringing_locked(0U);
            g_live.call.talk_start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (expired_after_pump) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    }
}

void live_sess_call_start_pump_owner(uint64_t rtc_gen)
{
    live_lock_acquire();
    const uint64_t gen = g_live.call.rtc_gen == rtc_gen ? live_snap_locked()->call.generation : 0U;
    live_lock_release();
    if (gen != 0U) try_commit_talking_owner(gen);
}

/* Only the first verified answer exchanges the ringing budget for a connection budget. */
void live_call_device_answer_owner(uint64_t gen, bool confirmed)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || live_snap_locked()->call.generation != gen || live_snap_locked()->call_is_wechat ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_DIALING) {
        live_lock_release();
        return;
    }
    xiaotai_err_t err = XIAOTAI_OK;
    if (g_live.call.peer == CALL_PEER_WAITING && !live_sess_deadline_expired(g_live.call.answer_deadline_us)) {
        g_live.call.peer = CALL_PEER_ANSWERED;
        err = live_call_restart_answer_locked(gen, g_live.config.answer_timeout_ms);
    }
    if (confirmed) g_live.call.peer = CALL_PEER_CONFIRMED;
    live_lock_release();
    if (err) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    else try_commit_talking_owner(gen);
}

/* ------------------------------------------- call worker / subscribe ops */

static void call_wire_failed(void *ctx)
{
    live_lock_acquire();
    uint64_t gen = live_snap_locked()->call.generation;
    bool call = g_live.call.rtc_gen && (uintptr_t)g_live.call.rtc_gen == (uintptr_t)ctx;
    live_lock_release();
    if (call) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
}

static void call_subscribed_owner(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.call.rtc_gen;
    uint64_t biz_gen = live_snap_locked()->call.generation;
    if (!rtc || (uintptr_t)rtc != (uintptr_t)ctx || g_live.call.subscription != CALL_SUB_PENDING || g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    if (!live_snap_locked()->call.cloud_connected || live_sess_deadline_expired(g_live.call.answer_deadline_us)) {
        bool connected = live_snap_locked()->call.cloud_connected;
        live_lock_release();
        live_sess_finish_call_owner(biz_gen, connected ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    if (!live_view_call_step_locked(CALL_SUBSCRIBED)) {
        live_lock_release();
        return;
    }
    g_live.call.subscription = CALL_SUB_ACTIVE;
    const bool wechat = live_snap_locked()->call_is_wechat;
    live_view_set_no_memory_locked(0U);
    const uint8_t down = g_live.call.down;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const bool portrait = live_local_portrait();
#endif
    const xiaotai_video_mode_t video = g_live.call.video_mode;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();
    const xiaotai_media_config_t mcfg = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true,
        .video = video, .down_video = down,
    };
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = {
        XIAOTAI_AUDIO_UP_PCMA_8K,
        wechat ? XIAOTAI_AUDIO_DOWN_PCMA_8K : XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS};
    xiaotai_h264_profile_t profile = XIAOTAI_H264_LIVE;
    if (video == XIAOTAI_VIDEO_H264)
        profile = !wechat ? XIAOTAI_H264_HD_WIDE :
                  portrait ? XIAOTAI_H264_HD_PORTRAIT : XIAOTAI_H264_HD_STANDARD;
    xiaotai_media_status_t mst = mops->prepare_audio
        ? mops->prepare_audio(rtc, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, profile, formats)
        : XIAOTAI_MEDIA_UNSUPPORTED;
#else
    const xiaotai_h264_profile_t h264_profile =
        (wechat && video == XIAOTAI_VIDEO_H264) ? XIAOTAI_H264_VOIP : XIAOTAI_H264_LIVE;
    xiaotai_media_status_t mst = mops->prepare_profile
                                     ? mops->prepare_profile(rtc, &mcfg,
                                                             XIAOTAI_PLAYBACK_CONTINUOUS, h264_profile)
                                     : XIAOTAI_MEDIA_OK;
#endif
    if (wechat) XIAOTAI_LOGI(LIVE_TAG, "wx media_prepare rtc=%llu video_mode=%u rc=%d",
                             (unsigned long long)rtc, (unsigned)video, (int)mst);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc;
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
        live_publish_locked(); /* The displayed generation changed, even on a same-call rebind. */
#endif
        bool stopping = g_live.ai_io_stopping;
        live_lock_release();
        /* Reset waits for this operation and owns the prepared pipeline. */
        if (stopping) return;
        if (mops->start) mst = mops->start(rtc);
        if (wechat) XIAOTAI_LOGI(LIVE_TAG, "wx media_start rtc=%llu video_mode=%u rc=%d",
                                 (unsigned long long)rtc, (unsigned)video, (int)mst);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        rollback_call_media_failure_owner(biz_gen, rtc, mst, XIAOTAI_OK);
        return;
    }
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    if (live_snap_locked()->call.generation == biz_gen && g_live.call.rtc_gen == rtc) {
        live_view_set_call_media_ready_locked(1U);
        live_publish_locked();
    }
    live_lock_release();
    try_commit_talking_owner(biz_gen);
}

static void call_subscribed(void *ctx)
{
    if (!live_sess_enter_operation()) return;
    call_subscribed_owner(ctx);
    live_sess_leave_operation();
}

static bool call_wire_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    bool match = !g_live.ai_io_stopping && g_live.call.rtc_gen == op->rtc_gen && g_live.call.subscription == CALL_SUB_PENDING;
    live_lock_release();
    return match;
}

static uint16_t next_voip_video_pull_seq(void)
{
    live_lock_acquire();
    uint16_t seq = (uint16_t)(g_live.call.voip_video_pull_seq + 1U);
    if (seq == 0U) seq = 1U;
    g_live.call.voip_video_pull_seq = seq;
    live_lock_release();
    return seq;
}

void live_sess_call_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    if (op->kind == LIVE_CALL_INFO) {
        live_call_info_worker(op);
        return;
    }
    if (op->kind != LIVE_CALL_SUBSCRIBE || !call_wire_current(op)) return;
    live_busy_wait_t wait = {0};
    xiaotai_err_t e;
    do {
        e = op->cops.rtc_subscribe_audio
            ? op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, op->wechat ? 0 : LIVE_AUDIO_STREAM_CALL, true)
            : XIAOTAI_ERR_NOT_SUPPORTED;
    } while (live_sess_busy_again(&wait, e, op, call_wire_current));
    if (!e && op->wechat && op->subscribe_video && call_wire_current(op)) {
        do {
            e = op->cops.rtc_subscribe_video
                ? op->cops.rtc_subscribe_video(op->cs, op->rtc_gen, 1, true)
                : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (live_sess_busy_again(&wait, e, op, call_wire_current));
        if (!e && call_wire_current(op)) {
            const uint16_t seq = next_voip_video_pull_seq();
            const uint8_t enabled = 1U;
            const uint32_t word = ((uint32_t)seq << 16) | VOIP_VIDEO_PULL_COMMAND;
            do {
                e = op->cops.rtc_send_command
                    ? op->cops.rtc_send_command(op->cs, op->rtc_gen, word, &enabled, sizeof enabled)
                    : XIAOTAI_ERR_NOT_SUPPORTED;
            } while (live_sess_busy_again(&wait, e, op, call_wire_current));
            XIAOTAI_LOGI(LIVE_TAG, "wx tx 0x1105 seq=%u err=%d", (unsigned)seq, (int)e);
        }
    }
    if (!e && op->payload_len && call_wire_current(op)) {
        do {
            e = op->cops.rtc_send_command
                ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                : XIAOTAI_ERR_NOT_SUPPORTED;
        } while (live_sess_busy_again(&wait, e, op, call_wire_current));
        XIAOTAI_LOGI(LIVE_TAG, "call tx 0x2000 err=%d", (int)e);
    }
    if (call_wire_current(op)) {
        if (e) XIAOTAI_LOGW(LIVE_TAG, "wire word=%u err=%d", (unsigned)op->word, (int)e);
        (void)xiaotai_run(e ? call_wire_failed : call_subscribed, (void *)(uintptr_t)op->rtc_gen);
    }
    if (!call_wire_current(op)) {
        live_sess_post_wire_drain_if_needed();
    }
}

bool live_sess_call_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE &&
          g_live.call.rtc_gen != 0U &&
          g_live.call.rtc_gen == ev->generation)) {
        return false;
    }
    const uint64_t biz_gen = live_snap_locked()->call.generation;
    const uint8_t state = live_snap_locked()->call.state;
    const bool incoming = live_snap_locked()->call.incoming != 0U;
    const bool expired = (incoming || live_snap_locked()->call_is_wechat) && state == XIAOTAI_UI_CALL_CONNECTING &&
                         (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us));
    const bool has_acc = g_live.call.has_access;
    const xiaotai_cloud_service_access_ref ref = g_live.call.access_ref;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    live_lock_release();

    if (expired && (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY ||
                    ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED)) {
        live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
        if (state == XIAOTAI_UI_CALL_CONNECTING && has_acc && cs && cops.rtc_connect) {
            const xiaotai_err_t err = live_sess_busy_can_run(LIVE_BUSY_CONNECT, ev->generation)
                ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
            if (live_sess_busy_later_owner(LIVE_BUSY_CONNECT, ev->generation, err)) return true;
            if (err != XIAOTAI_OK) {
                live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            } else {
                /* rtc_connect transferred the invitation to RTC teardown. */
                live_lock_acquire();
                if (g_live.call.rtc_gen == ev->generation) g_sess.incoming = (live_sess_voip_rejection_t){0};
                live_lock_release();
            }
        }
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (state == XIAOTAI_UI_CALL_CONNECTING || state == XIAOTAI_UI_CALL_DIALING) {
            bool late_expired = false, timer_failed = false;
            live_lock_acquire();
            if (!g_live.ai_io_stopping && live_snap_locked()->call.generation == biz_gen &&
                g_live.call.rtc_gen == ev->generation &&
                live_snap_locked()->call.state == state) {
                if ((incoming || live_snap_locked()->call_is_wechat) &&
                    (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us))) {
                    late_expired = true;
                } else if (live_snap_locked()->call_is_wechat && !live_snap_locked()->call.cloud_connected &&
                           live_call_restart_answer_locked(biz_gen, WECHAT_STAGE_MS)) {
                    timer_failed = true;
                } else {
                    live_view_set_call_cloud_connected_locked(1U);
                    live_publish_locked();
                }
            }
            live_lock_release();
            if (timer_failed) {
                live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            } else if (late_expired) {
                live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            } else {
                try_commit_talking_owner(biz_gen);
            }
        }
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
        /* The result is OK when a side hung up and an error when the link failed. */
        const xiaotai_ui_call_reason_t reason = state == XIAOTAI_UI_CALL_TALKING && ev->result == XIAOTAI_OK
                                                    ? XIAOTAI_UI_PEER_HANGUP : XIAOTAI_UI_CLOUD_FAILED;
        live_sess_finish_call_owner(biz_gen, reason, true);
        return true;
    }
    return true;
}

static void call_peer_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[48];
    size_t count;
    if (ev->size > sizeof ev->data ||
        xiaotai_json_parse((const char *)ev->data, ev->size, tokens, 48, &count, &doc)) return;
    char room[65];
    if (xiaotai_json_string(&doc, xiaotai_json_get(&doc, 0, "room_id"), room, sizeof room, NULL)) return;
    live_lock_acquire();
    uint64_t gen = live_snap_locked()->call.generation;
    bool match = g_live.call.rtc_gen == ev->generation && live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING &&
                 !live_snap_locked()->call_is_wechat && g_live.call.peer != CALL_PEER_CONFIRMED && room[0] && !strcmp(room, g_live.call_room);
    if (match) {
        if (g_live.call.confirm_timer_id) xiaotai_timer_cancel(g_live.call.confirm_timer_id);
        g_live.call.confirm_timer_id = 0;
    }
    live_lock_release();
    if (match) {
        XIAOTAI_LOGI(LIVE_TAG, "call rx 0x2000");
        live_call_device_answer_owner(gen, true);
    }
}

void live_sess_call_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    ++g_sess.view_depth;
    const bool wx = live_snap_locked()->call_is_wechat;
    const bool confirm = wx && g_live.call.rtc_gen == ev->generation && live_snap_locked()->call.cloud_connected &&
                         live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING && g_live.call.peer != CALL_PEER_CONFIRMED;
    const uint64_t gen = live_snap_locked()->call.generation;
    if (confirm) g_live.call.peer = CALL_PEER_CONFIRMED;
    live_lock_release();

    if (confirm) {
        XIAOTAI_LOGI(LIVE_TAG, "wx rx 0x2000 rtc=%llu", (unsigned long long)ev->generation);
        try_commit_talking_owner(gen);
    }
    if (!wx) call_peer_command(ev);

    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}
