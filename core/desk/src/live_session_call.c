// SPDX-License-Identifier: MIT
/* WeChat VoIP and device 1:1 call domain for core/desk live session. */
#include "live_session_internal.h"

#include <string.h>

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
#include "local.h"
#endif
#include "xiaotai/json.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

void live_sess_cancel_call_timers_locked(void)
{
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    xiaotai_timer_cancel(g_live.link_timer_id);
    g_live.link_timer_id = 0U;
    g_live.link_deadline_us = 0;
    if (g_live.answer_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.answer_timer_id);
        g_live.answer_timer_id = 0U;
    }
    if (g_live.confirm_timer_id) xiaotai_timer_cancel(g_live.confirm_timer_id);
    g_live.confirm_timer_id = 0;
    g_live.peer_answered = g_live.peer_confirmed = false;
    g_live.subscribing = g_live.subscribed = false;
    g_live.ring_deadline_us = 0;
    g_live.answer_deadline_us = 0;
}

/* Owner calls hold g_sess.view_depth. Reset calls only after the owner and wire
 * worker have drained. No new outgoing attempt can replace a pending one. */
xiaotai_err_t live_sess_flush_voip_cancel(void)
{
    live_lock_acquire();
    const live_sess_voip_attempt_t op = g_sess.cancel_pending;
    if (op.attempt) ++g_sess.view_depth;
    live_lock_release();
    if (!op.attempt) return XIAOTAI_OK;
    const xiaotai_err_t err = op.cancel(op.session, op.attempt);
    live_lock_acquire();
    if (err != XIAOTAI_ERR_BUSY && g_sess.cancel_pending.attempt == op.attempt)
        g_sess.cancel_pending = (live_sess_voip_attempt_t){0};
    live_sess_leave_view_locked();
    live_lock_release();
    return err;
}

bool live_sess_has_voip_rejection_locked(void)
{
    return g_sess.reject_pending[0].session || g_sess.reject_pending[1].session;
}

bool live_sess_flush_voip_rejections(void)
{
    bool busy = false;
    for (unsigned i = 0; i < 2; ++i) {
        live_lock_acquire();
        const live_sess_voip_rejection_t op = g_sess.reject_pending[i];
        if (op.session) ++g_sess.view_depth;
        live_lock_release();
        if (!op.session) continue;
        const xiaotai_err_t err = op.reject(op.session, op.ref, op.reason);
        live_lock_acquire();
        if (err == XIAOTAI_ERR_BUSY) busy = true;
        else g_sess.reject_pending[i] = (live_sess_voip_rejection_t){0};
        live_sess_leave_view_locked();
        live_lock_release();
    }
    return busy;
}

static void reject_voip_owner(live_sess_voip_rejection_t op)
{
    if (!op.session || !op.reject) return;
    live_lock_acquire();
    /* The cloud retains both references until rejection or peer expiry. */
    g_sess.reject_pending[g_sess.reject_pending[0].session ? 1 : 0] = op;
    live_lock_release();
    if (live_sess_flush_voip_rejections()) live_sess_arm_drain_retry_owner();
}

/* -------------------------------------------------------- call lifecycle */

static void resolve_peer_name_locked(const char *peer_id, char out[65])
{
    if (!peer_id || !peer_id[0]) {
        out[0] = '\0';
        return;
    }
    for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
        if (strcmp(g_live.devices[i].id, peer_id) == 0 && g_live.devices[i].name[0] != '\0') {
            live_copy_utf8(out, 65U, g_live.devices[i].name);
            return;
        }
    }
    live_copy_utf8(out, 65U, peer_id);
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
static void on_ring_timeout(void *ctx);

/* Caller holds live_lock. Moving an invitation keeps its generation, timer
 * and original absolute expiry. No queued invitation owns a media resource. */
static live_waiting_call_t take_waiting_locked(unsigned slot)
{
    live_waiting_call_t *q = g_sess.waiting;
    const live_waiting_call_t item = q[slot];
    --g_sess.waiting_count;
    memmove(q + slot, q + slot + 1, (g_sess.waiting_count - slot) * sizeof *q);
    q[g_sess.waiting_count] = (live_waiting_call_t){0};
    return item;
}

void live_sess_cancel_waiting_locked(void)
{
    while (g_sess.waiting_count) xiaotai_timer_cancel(take_waiting_locked(0).timer);
}

void live_sess_drop_online_rings_locked(void)
{
    /* VoIP references belong to one login. Device invitations are keyed by room. */
    for (unsigned i = g_sess.waiting_count; i; --i)
        if (g_sess.waiting[i - 1].wechat)
            xiaotai_timer_cancel(take_waiting_locked(i - 1).timer);
}

static bool wait_for_answer_locked(const xiaotai_cloud_service_call_signal *device,
                                   const live_sess_voip_rejection_t *wx,
                                   const char *name, bool video)
{
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_sess.waiting_count == LIVE_WAITING_CALLS)
        return false;

    const uint64_t gen = live_alloc_gen_locked();
    const uint32_t ms = g_live.config.ring_timeout_ms;
    live_waiting_call_t item = {
        .call = {.state = XIAOTAI_UI_CALL_RINGING, .generation = gen, .incoming = 1, .ringing = 1, .video = video},
        .deadline = xiaotai_time_us() + (int64_t)ms * 1000,
        .wechat = wx != NULL,
    };
    if (xiaotai_timer_start(ms, on_ring_timeout, (void *)(uintptr_t)gen, &item.timer)) return false;
    if (wx) {
        item.voip = *wx;
        live_copy_utf8(item.call.peer, sizeof item.call.peer, name);
    } else {
        live_copy_utf8(item.room, sizeof item.room, device->room_id);
        live_copy_utf8(item.peer, sizeof item.peer, device->caller_id);
        resolve_peer_name_locked(device->caller_id, item.call.peer);
    }
    g_sess.waiting[g_sess.waiting_count++] = item;
    live_publish_locked();
    return true;
}

static void show_ring_locked(const live_waiting_call_t *item)
{
    g_live.snap.call = item->call;
    g_live.wechat = item->wechat;
    g_live.confirmed = false;
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    g_live.snap.call_is_wechat = item->wechat;
    g_live.ring_deadline_us = item->deadline;
    g_live.ring_timer_id = item->timer;
    g_live.call_online = item->wechat ? item->voip.ref.opaque[0] : 0U;
    g_live.voip_ref = item->voip.ref;
    g_sess.incoming = item->voip;
    memcpy(g_live.call_room, item->room, sizeof g_live.call_room);
    memcpy(g_live.call_peer_id, item->peer, sizeof g_live.call_peer_id);
    g_live.call_orig_video_dir = item->call.video ? XIAOTAI_UI_CALL_VIDEO_SENDRECV : XIAOTAI_UI_CALL_VIDEO_NONE;
    g_live.snap.call_video_dir = g_live.call_orig_video_dir;
    g_live.snap.no_memory = 0U;
}

static void select_ring_locked(unsigned slot)
{
    live_waiting_call_t first = {
        .call = g_live.snap.call, .deadline = g_live.ring_deadline_us,
        .timer = g_live.ring_timer_id, .voip = g_sess.incoming, .wechat = g_live.wechat,
    };
    memcpy(first.room, g_live.call_room, sizeof first.room);
    memcpy(first.peer, g_live.call_peer_id, sizeof first.peer);
    const live_waiting_call_t selected = g_sess.waiting[slot];
    memmove(g_sess.waiting + 1, g_sess.waiting, slot * sizeof first);
    g_sess.waiting[0] = first;
    show_ring_locked(&selected);
    live_publish_locked();
}

/* Detach before calling any cloud operation. A nested callback must never
 * see a second offer to answer or reject an offer from a later session. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_err_t (*reject)(xiaotai_cloud_service_session *, const char *);
    unsigned count;
    struct {
        live_sess_voip_rejection_t voip;
        char room[64];
    } item[LIVE_WAITING_CALLS];
} waiting_rejections_t;

static void decline_locked(waiting_rejections_t *out, unsigned slot)
{
    const live_waiting_call_t item = take_waiting_locked(slot);
    xiaotai_timer_cancel(item.timer);
    out->session = g_live.cloud_session;
    out->reject = g_live.cloud_ops.call_reject;
    out->item[out->count].voip = item.voip;
    memcpy(out->item[out->count].room, item.room, sizeof item.room);
    ++out->count;
}

static void send_declines_owner(const waiting_rejections_t *list)
{
    for (unsigned i = 0; i < list->count; ++i) {
        if (list->item[i].room[0])
            live_sess_add_call_notice(LIVE_NOTICE_REJECT, list->session, list->reject, list->item[i].room);
        else
            reject_voip_owner(list->item[i].voip);
    }
    if (list->count) live_sess_start_call_notices();
}
#endif

static uint8_t compute_call_video_dir(bool up_video, uint8_t down_video)
{
    if (up_video && down_video != 0U) return XIAOTAI_UI_CALL_VIDEO_SENDRECV;
    if (up_video) return XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    if (down_video != 0U) return XIAOTAI_UI_CALL_VIDEO_RECVONLY;
    return XIAOTAI_UI_CALL_VIDEO_NONE;
}

static void record_recent_call_locked(xiaotai_ui_call_reason_t reason)
{
    xiaotai_ui_recent_call_t entry = {0};
    entry.is_wechat = g_live.wechat ? 1U : 0U;
    if (g_live.snap.call.incoming) {
        entry.direction = g_live.call_talked ? (uint8_t)XIAOTAI_UI_CALL_DIR_INCOMING
                                             : (uint8_t)XIAOTAI_UI_CALL_DIR_MISSED;
    } else {
        entry.direction = (uint8_t)XIAOTAI_UI_CALL_DIR_OUTGOING;
    }
    entry.video = g_live.snap.call.video;
    entry.end_reason = (uint8_t)reason;
    entry.contact_index_valid = g_live.call_contact_index_valid ? 1U : 0U;
    entry.contact_index = g_live.call_contact_index_valid ? g_live.call_contact_index : 0U;
    if (g_live.call_talked && g_live.call_talk_start_us > 0) {
        const int64_t elapsed_us = xiaotai_time_us() - g_live.call_talk_start_us;
        if (elapsed_us > 0) {
            const uint64_t secs = (uint64_t)elapsed_us / 1000000ULL;
            entry.duration_s = secs > UINT32_MAX ? UINT32_MAX : (uint32_t)secs;
        }
    }
    if (g_live.wall_clock_synced && g_live.wall_clock_anchor_unix_s > 0) {
        const int64_t delta_us = xiaotai_time_us() - g_live.wall_clock_anchor_mono_us;
        const int64_t unix_s = g_live.wall_clock_anchor_unix_s + (delta_us > 0 ? (delta_us / 1000000LL) : 0LL);
        if (unix_s > 0) {
            entry.timestamp_s = unix_s > UINT32_MAX ? UINT32_MAX : (uint32_t)unix_s;
        }
    }
    live_copy_utf8(entry.peer, sizeof entry.peer, g_live.snap.call.peer);

    const uint8_t prev_count = g_live.snap.recent_calls_count;
    const size_t keep = prev_count < LIVE_MAX_RECENT_CALLS ? (size_t)prev_count : (size_t)(LIVE_MAX_RECENT_CALLS - 1U);
    if (keep > 0U) {
        memmove(&g_live.recent_calls[1], &g_live.recent_calls[0], keep * sizeof g_live.recent_calls[0]);
    }
    g_live.recent_calls[0] = entry;
    g_live.snap.recent_calls_count = (uint8_t)(keep + 1U);
    ++g_live.snap.recent_calls_revision;
}

void live_sess_finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources)
{
    bool active_match = false;
    bool cancel = false;
    bool check_sys = false;
    bool hold_lease_for_drain = false;
    live_sess_voip_rejection_t decline = {0};
    uint64_t rtc_gen = 0U;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    waiting_rejections_t others = {0};
    bool offline_ring = false;
#endif
    live_lock_acquire();
    if (g_live.snap.call.generation == gen && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        const bool offline_wechat = g_live.wechat && !g_live.net_connected &&
                                    g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING;
#endif
        active_match = true;
        record_recent_call_locked(reason);
        /* Readers count a running call themselves, a finished one keeps the length just recorded. */
        g_live.snap.call.talking_s = g_live.recent_calls[0].duration_s;
        if (g_live.wechat) {
            const bool local = reason != XIAOTAI_UI_PEER_CANCEL && reason != XIAOTAI_UI_PEER_REJECT &&
                               reason != XIAOTAI_UI_PEER_HANGUP;
            cancel = local && g_sess.outgoing.attempt == gen;
            if (local && g_live.snap.call.incoming) decline = g_sess.incoming;
        }
        g_sess.incoming = (live_sess_voip_rejection_t){0};
        if (cancel) g_sess.cancel_pending = g_sess.outgoing;
        g_sess.outgoing = (live_sess_voip_attempt_t){0};
        g_live.call_online = 0;
        memset(g_live.dial_ends, 0, sizeof g_live.dial_ends);
        g_live.next_dial_end = 0U;
        g_live.wechat = g_live.confirmed = false;
        g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.call_down = 0;
        g_live.call_orig_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.call_talked = false;
        g_live.call_contact_index_valid = false;
        g_live.call_contact_index = 0U;
        ++g_sess.view_depth;
        /* An access request reserves a generation before opening any RTC. */
        const bool awaiting_access = g_live.snap.call.incoming &&
                                     g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
                                     !g_live.call_has_access;
        rtc_gen = awaiting_access ? 0U : g_live.call_rtc_gen;
        g_live.info_ready_rtc = 0U;
        g_live.call_rtc_gen = 0U;
        live_sess_cancel_call_timers_locked();
        g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
        g_live.snap.call.ringing = 0U;
        g_live.snap.call.previous_released = 0U;
        g_live.snap.call.cloud_connected = 0U;
        g_live.snap.call.media_ready = 0U;
        g_live.snap.call.end_reason = (uint8_t)reason;
        g_live.snap.call_mic_muted = 0U;
        g_live.snap.call_camera_off = 0U;
        g_live.snap.call_video_rotation = 0U;
        g_live.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.snap.call_is_wechat = 0U;
        g_live.call_has_access = false;
        g_live.handover_pending = false;
        g_live.handover_gen = 0U;
        g_live.handover_drain_err = XIAOTAI_OK;
        g_live.answer_wait_lease_retry = false;
        g_live.voip_access_retry_pending = false;
        g_live.voip_access_retry_gen = 0U;
        g_live.call_talk_start_us = 0;
        hold_lease_for_drain = g_live.call_lease.active && g_live.call_lease_draining_rtc_gen != 0U &&
                               g_live.draining_rtc_gen == g_live.call_lease_draining_rtc_gen &&
                               !g_live.ai_io_stopping;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (g_live.ai_io_stopping) {
            live_sess_cancel_waiting_locked();
        } else if (live_sess_system_busy_locked() || (reason == XIAOTAI_UI_CLOUD_FAILED && !offline_wechat && !g_live.net_connected)) {
            while (g_sess.waiting_count) decline_locked(&others, 0);
        } else if (g_sess.waiting_count) {
            const live_waiting_call_t next = take_waiting_locked(0);
            show_ring_locked(&next);
            offline_ring = !g_live.net_connected;
        }
#endif
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        live_publish_locked();
    }
    live_lock_release();

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    send_declines_owner(&others);
    if (offline_ring) live_session_on_link_lost();
#endif
    if (cancel && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY) live_sess_arm_drain_retry_owner();
    if (decline.session) reject_voip_owner(decline);
    if (active_match && teardown_resources) {
        if (rtc_gen != 0U) {
            (void)live_sess_stop_pump_if_running(rtc_gen);
            (void)live_sess_stop_media_for_gen(rtc_gen);
            if (live_sess_stop_cloud_rtc(rtc_gen) == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                g_live.draining_rtc_gen = rtc_gen;
                if (g_live.call_lease.active && !g_live.ai_io_stopping) {
                    g_live.call_lease_draining_rtc_gen = rtc_gen;
                    hold_lease_for_drain = true;
                }
                live_lock_release();
                live_sess_arm_rtc_drain_retry_owner(rtc_gen);
            }
        } else {
            /* Answering timed out/aborted before starting a new call RTC:
             * opportunistically re-verify any previously BUSY draining RTC. */
            (void)live_sess_recheck_draining_rtc_owner();
        }
    }
    if (active_match && !hold_lease_for_drain) {
        live_sess_lease_release_owner(&g_live.call_lease);
    }
    if (active_match) {
        live_lock_acquire();
        check_sys = !g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE;
        live_sess_leave_view_locked();
        live_lock_release();
        if (check_sys) live_sess_try_complete_pending_system_action_owner();
        /* A call that only rang held no lease, so nothing else brings the listener back. */
        live_sess_schedule_passive_view_reconcile();
    }
}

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
        if (g_live.call_lease.active && !g_live.ai_io_stopping) {
            g_live.call_lease_draining_rtc_gen = rtc_gen;
        }
    }
    if (g_live.snap.call.generation == biz_gen && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        g_live.snap.call.media_ready = 0U;
        g_live.snap.no_memory = original_media_status == XIAOTAI_MEDIA_NO_MEMORY || pump_start_err == XIAOTAI_ERR_NO_MEM;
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
    uint64_t gen = g_live.snap.call.generation;
    bool match = g_live.confirm_timer_id && (uintptr_t)gen == (uintptr_t)ctx;
    if (match) {
        g_live.confirm_timer_id = 0;
        g_live.peer_confirmed = true;
    }
    live_lock_release();
    if (match) try_commit_talking_owner(gen);
}

/* The callee confirms only after subscription. Older peers may omit the
 * confirmation, but the caller must still have both P2P and cloud answer. */
static void subscribe_call_owner(uint64_t gen)
{
    live_lock_acquire();
    bool incoming = g_live.snap.call.incoming;
    if (g_live.ai_io_stopping || g_live.snap.call.generation != gen ||
        !g_live.snap.call.cloud_connected || g_live.subscribing || g_live.subscribed ||
        (!incoming && !g_live.peer_answered)) {
        live_lock_release();
        return;
    }
    if (g_live.wechat && !g_live.confirmed) {
        live_lock_release();
        return;
    }
    if (!g_live.wechat && !incoming && !g_live.peer_confirmed) {
        uint32_t timer = g_live.confirm_timer_id;
        live_lock_release();
        if (timer) return;
        if (xiaotai_timer_start(CALL_SETTLE_MS, confirm_timeout, (void *)(uintptr_t)gen, &timer)) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        live_lock_acquire();
        g_live.confirm_timer_id = timer;
        live_lock_release();
        return;
    }
    g_live.subscribing = true;
    live_ai_io_op_t op = {.kind = LIVE_CALL_SUBSCRIBE, .biz_gen = gen, .rtc_gen = g_live.call_rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = CALL_COMMAND};
    xiaotai_err_t err = XIAOTAI_OK;
    op.wechat = g_live.wechat;
    op.subscribe_video = g_live.call_down != 0;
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
    if (g_live.snap.call.generation == gen &&
        (g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING || g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING)) {
        if (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us)) {
            expired = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            ready = true;
            video = (g_live.snap.call.video != 0U) || (g_live.call_down != 0U);
            rtc_gen = g_live.call_rtc_gen;
        }
    }
    const bool wechat = g_live.wechat;
    bool needs_subscription = !g_live.subscribed;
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
    if (g_live.snap.call.generation == gen &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
        g_live.call_rtc_gen == rtc_gen) {
        if (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us)) {
            expired_after_pump = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            live_sess_cancel_call_timers_locked();
            g_live.snap.call.state = XIAOTAI_UI_CALL_TALKING;
            g_live.snap.call.ringing = 0U;
            g_live.call_talked = true;
            g_live.call_talk_start_us = xiaotai_time_us();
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
    const uint64_t gen = g_live.call_rtc_gen == rtc_gen ? g_live.snap.call.generation : 0U;
    live_lock_release();
    if (gen != 0U) try_commit_talking_owner(gen);
}

static void on_ring_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    const unsigned slot = live_waiting_index_locked(gen);
    if (slot != LIVE_WAITING_CALLS) {
        const live_waiting_call_t item = take_waiting_locked(slot);
        live_publish_locked();
        live_lock_release();
        if (item.wechat) reject_voip_owner(item.voip);
        return;
    }
#endif
    if (g_live.snap.call.generation == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING) {
        g_live.ring_timer_id = 0U;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    /* RING_TIMEOUT leaves any existing foreground activity untouched! */
    live_sess_finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
}

#define RING_LINK_GRACE_MS 8000U

static void on_link_grace(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    live_lock_acquire();
    const bool lost = g_live.snap.call.generation == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING &&
                      g_live.link_deadline_us != 0;
    g_live.link_timer_id = 0U;
    g_live.link_deadline_us = 0;
    live_lock_release();
    if (lost) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, false);
}

/* A WeChat invitation belongs to one online generation and cannot be answered
 * after the next login, so its ringing page ends with the link. A device call is
 * answered by room id and survives a short drop. */
static void link_lost_owner(void *ctx)
{
    (void)ctx;
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    const uint64_t gen = g_live.snap.call.generation;
    bool end = !g_live.net_connected && g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (end) live_sess_drop_online_rings_locked();
#endif
    if (end && g_live.wechat) {
        /* No request can reach the platform now, and this one is void after the next login. */
        g_sess.incoming = (live_sess_voip_rejection_t){0};
    } else if (end) {
        if (g_live.link_deadline_us == 0) {
            xiaotai_timer_cancel(g_live.link_timer_id);
            g_live.link_timer_id = 0U;
            g_live.link_deadline_us = xiaotai_time_us() + (int64_t)RING_LINK_GRACE_MS * 1000;
            end = xiaotai_timer_start(RING_LINK_GRACE_MS, on_link_grace, (void *)(uintptr_t)gen,
                                      &g_live.link_timer_id) != XIAOTAI_OK;
        } else {
            end = false;
        }
    }
    live_lock_release();
    if (end) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, false);
    live_sess_leave_operation();
}

void live_session_on_link_lost(void)
{
    if (!xiaotai_framework_active()) return;
    if (xiaotai_on_owner()) link_lost_owner(NULL);
    else if (xiaotai_run(link_lost_owner, NULL) != XIAOTAI_OK) XIAOTAI_LOGW(LIVE_TAG, "link lost: owner queue full");
}

void live_sess_on_answer_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    char room[64] = {0};
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    if (g_live.snap.call.generation == gen && live_sess_deadline_expired(g_live.answer_deadline_us) &&
        (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
         g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
         g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING)) {
        if (!g_live.snap.call.incoming) memcpy(room, g_live.call_room, sizeof room);
        g_live.answer_timer_id = 0U;
        ++g_sess.view_depth;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    live_sess_add_call_notice(LIVE_NOTICE_END, cs, cops.call_cancel, room);
    live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    live_sess_start_call_notices();
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

static xiaotai_err_t restart_answer_locked(uint64_t gen, uint32_t ms)
{
    if (g_live.answer_timer_id) xiaotai_timer_cancel(g_live.answer_timer_id);
    g_live.answer_timer_id = 0;
    g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)ms * 1000;
    return xiaotai_timer_start(ms, live_sess_on_answer_timeout, (void *)(uintptr_t)gen, &g_live.answer_timer_id);
}

/* Only the first verified answer exchanges the ringing budget for a connection budget. */
static void device_answer_owner(uint64_t gen)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || g_live.snap.call.generation != gen || g_live.wechat ||
        g_live.snap.call.state != XIAOTAI_UI_CALL_DIALING) {
        live_lock_release();
        return;
    }
    xiaotai_err_t err = XIAOTAI_OK;
    if (!g_live.peer_answered && !live_sess_deadline_expired(g_live.answer_deadline_us)) {
        g_live.peer_answered = true;
        err = restart_answer_locked(gen, g_live.config.answer_timeout_ms);
    }
    live_lock_release();
    if (err) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    else try_commit_talking_owner(gen);
}

/* The platform is still busy with another request, such as a contact refresh or
 * the call request an early answer overtook. Go back to ANSWERING and ask again
 * from the drain retry timer. answer_deadline_us still ends the call. */
static bool retry_call_access_owner(uint64_t gen, uint64_t rtc_gen)
{
    live_lock_acquire();
    const bool retry = g_live.snap.call.generation == gen && g_live.call_rtc_gen == rtc_gen &&
                       g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
                       live_sess_busy_wait_locked(&g_live.call_access_wait, gen);
    if (retry) {
        g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
        g_live.call_rtc_gen = 0U;
        g_live.voip_access_retry_pending = true;
        g_live.voip_access_retry_gen = gen;
        live_publish_locked();
    }
    live_lock_release();
    if (retry) live_sess_arm_drain_retry_owner();
    return retry;
}

static void start_call_rtc_owner(uint64_t gen, uint64_t rtc, xiaotai_err_t err,
                                 xiaotai_cloud_service_access_ref ref)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || g_live.snap.call.generation != gen ||
        g_live.snap.call.state != XIAOTAI_UI_CALL_CONNECTING || g_live.call_rtc_gen != rtc) {
        live_lock_release();
        return;
    }
    const bool expired = g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us);
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    if (!expired && !err) {
        g_live.voip_access_retry_pending = false;
        g_live.voip_access_retry_gen = 0U;
        g_live.call_access_ref = ref;
        g_live.call_has_access = true;
    }
    live_lock_release();
    if (expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (!err) err = cops.rtc_start ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc)
                                   : XIAOTAI_ERR_NOT_SUPPORTED;
    if (err == XIAOTAI_ERR_BUSY && retry_call_access_owner(gen, rtc)) return;
    if (err) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    live_lock_acquire();
    live_sess_clear_older_draining_locked(rtc);
    live_lock_release();
}

static void call_info_done(void *ctx)
{
    (void)ctx;
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    const uint64_t rtc = g_live.info_ready_rtc;
    const uint64_t gen = g_live.info_biz_gen;
    const bool online = g_live.cloud_online && g_live.info_online_gen == g_live.online_gen &&
                        g_live.has_cloud_ops && g_live.cloud_session;
    const xiaotai_err_t err = online ? g_live.info_err : XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_cloud_service_access_ref ref = g_live.info_ref;
    g_live.info_ready_rtc = 0U;
    live_lock_release();
    if (rtc) start_call_rtc_owner(gen, rtc, err, ref);
    live_sess_leave_operation();
}

static bool info_current_locked(const live_ai_io_op_t *op)
{
    return !g_live.ai_io_stopping && g_live.snap.call.generation == op->biz_gen &&
           g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING && g_live.call_rtc_gen == op->rtc_gen;
}

static void call_info_worker(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool current = info_current_locked(op) && !live_sess_deadline_expired(g_live.answer_deadline_us);
    const bool online = g_live.cloud_online && g_live.online_gen == op->online_gen && g_live.cloud_session == op->cs;
    live_lock_release();
    if (!current) return;
    xiaotai_cloud_service_access acc = {0};
    const xiaotai_err_t err = online ? op->cops.call_info(op->cs, op->handoff.peer_id, op->handoff.call_room, &acc)
                                     : XIAOTAI_ERR_INVALID_STATE;
    live_lock_acquire();
    if (!info_current_locked(op)) {
        live_lock_release();
        return;
    }
    g_live.info_ready_rtc = op->rtc_gen;
    g_live.info_biz_gen = op->biz_gen;
    g_live.info_online_gen = op->online_gen;
    g_live.info_err = g_live.cloud_session == op->cs ? err : XIAOTAI_ERR_INVALID_STATE;
    g_live.info_ref = acc.ref;
    live_lock_release();
    while (xiaotai_framework_active() && xiaotai_run(call_info_done, NULL) != XIAOTAI_OK) {
        live_lock_acquire();
        const bool retry = info_current_locked(op) && !live_sess_deadline_expired(g_live.answer_deadline_us);
        live_lock_release();
        if (!retry) break;
        xiaotai_delay_ms(5U);
    }
}

static void enter_call_connecting_owner(uint64_t gen)
{
    char peer_id[65];
    char room_id[64];
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    uint64_t rtc_gen = 0U;

    live_lock_acquire();
    if (g_live.snap.call.generation != gen || g_live.snap.call.state != XIAOTAI_UI_CALL_ANSWERING) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (live_sess_system_busy_locked()) {
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_LOCAL_HANGUP, true);
        return;
    }
    if ((g_live.snap.call.incoming != 0U || g_live.wechat) &&
        (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us))) {
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (g_live.draining_rtc_gen != 0U) {
        live_lock_release();
        return;
    }
    if (live_sess_call_end_pending_locked()) {
        /* The platform is still hearing about an earlier call. */
        g_live.voip_access_retry_pending = true;
        g_live.voip_access_retry_gen = gen;
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }
    rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.call_rtc_gen = rtc_gen;
    g_live.snap.call.previous_released = 1U;
    g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    memcpy(peer_id, g_live.call_peer_id, sizeof peer_id);
    memcpy(room_id, g_live.call_room, sizeof room_id);
    const bool wechat = g_live.wechat;
    const xiaotai_cloud_service_voip_ref ref = g_live.voip_ref;
    const uint64_t online = g_live.online_gen;
    /* Already there when only rtc_start was busy last time. */
    const bool has_access = g_live.call_has_access;
    const xiaotai_cloud_service_access_ref access = g_live.call_access_ref;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    live_publish_locked();
    live_lock_release();

    if (!has_cloud) return;
    if (!has_access && !wechat && cops.call_info) {
        live_ai_io_op_t op = {.kind = LIVE_CALL_INFO, .biz_gen = gen, .rtc_gen = rtc_gen,
                              .online_gen = online, .cs = cs, .cops = cops};
        memcpy(op.handoff.peer_id, peer_id, sizeof peer_id);
        memcpy(op.handoff.call_room, room_id, sizeof room_id);
        if (live_sess_enqueue_ai_io(&op)) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    xiaotai_cloud_service_access acc = {.ref = access};
    xiaotai_err_t err = XIAOTAI_OK;
    if (!has_access && wechat) err = cops.voip_access ? cops.voip_access(cs, ref, &acc) : XIAOTAI_ERR_NOT_SUPPORTED;
    start_call_rtc_owner(gen, rtc_gen, err, acc.ref);
}

void live_sess_retry_voip_access_owner(void)
{
    uint64_t gen = 0U;
    bool run = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.voip_access_retry_pending &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
        g_live.snap.call.generation == g_live.voip_access_retry_gen) {
        gen = g_live.voip_access_retry_gen;
        g_live.voip_access_retry_pending = false;
        if (g_live.call_access_wait.gen == gen && !live_sess_busy_wait_locked(&g_live.call_access_wait, gen)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        run = true;
    } else if (g_live.voip_access_retry_pending) {
        g_live.voip_access_retry_pending = false;
        g_live.voip_access_retry_gen = 0U;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    live_lock_release();
    if (!run || gen == 0U) return;
    const xiaotai_err_t drain_err = live_sess_recheck_draining_rtc_owner();
    if (drain_err == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        if (!g_live.ai_io_stopping && g_live.snap.call.generation == gen &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING) {
            g_live.voip_access_retry_pending = true;
            g_live.voip_access_retry_gen = gen;
        }
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, true);
        return;
    }
    enter_call_connecting_owner(gen);
}

void live_sess_handover_complete_job(void *ctx)
{
    live_sess_handover_msg_t *msg = (live_sess_handover_msg_t *)ctx;
    const uint64_t gen = msg->generation;
    const xiaotai_err_t res = msg->result;
    xiaotai_mem_free(msg);
    live_session_on_handover_complete(gen, res);
}

static void teardown_orphaned_ending_ai_owner(void)
{
    bool teardown_ending_ai = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
        live_sess_clear_ai_handoff_locked();
        teardown_ending_ai = true;
    }
    live_lock_release();
    if (teardown_ending_ai) (void)live_sess_teardown_fg_activity_owner();
}

void live_sess_on_answer_lease_failed_owner(uint64_t gen, bool timed_out)
{
    bool still_answering = false;
    bool expired = timed_out;
    live_lock_acquire();
    still_answering = !g_live.ai_io_stopping &&
                      g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering && !expired) {
        expired = g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us);
    }
    live_lock_release();
    if (!still_answering) return;
    live_sess_finish_call_owner(gen, expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_HANDOVER_FAILED, false);
    teardown_orphaned_ending_ai_owner();
}

void live_sess_on_answer_lease_granted_owner(uint64_t gen)
{
    bool still_answering = false;
    bool ans_expired = false;
    bool defer = false;
    uint64_t drain_gen = 0U;
    xiaotai_err_t drain_err = XIAOTAI_OK;

    live_lock_acquire();
    still_answering = !g_live.ai_io_stopping &&
                      !live_sess_system_busy_locked() &&
                      g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering) {
        ans_expired = g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us);
        defer = g_live.handover_defer;
        drain_gen = g_live.draining_rtc_gen;
        drain_err = g_live.handover_drain_err;
        g_live.handover_drain_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (!still_answering) {
        live_sess_lease_release_owner(&g_live.call_lease);
        return;
    }
    if (ans_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    if (drain_gen != 0U) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        live_lock_acquire();
        still_answering = g_live.handover_pending &&
                          g_live.handover_gen == gen &&
                          g_live.snap.call.generation == gen &&
                          g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        ans_expired = still_answering &&
                      (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us));
        drain_gen = g_live.draining_rtc_gen;
        live_lock_release();
        if (!still_answering) return;
        if (ans_expired) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (drain_gen != 0U) return;
    }

    if (!defer) {
        live_sess_handover_msg_t *msg =
            (live_sess_handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
        if (!msg) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        msg->generation = gen;
        msg->result = XIAOTAI_OK;
        if (xiaotai_run(live_sess_handover_complete_job, msg) != XIAOTAI_OK) {
            xiaotai_mem_free(msg);
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        }
    }
}

static bool answer_busy_lease_returning_owner(live_lease_t *slot)
{
    bool returning = false;
    bool check_snap = false;
    xiaotai_lease_key_t key = {0};

    live_lock_acquire();
    const bool can_wait = !g_live.ai_io_stopping &&
                          !xiaotai_quiesced() && !xiaotai_restart_pending();
    if (can_wait && slot->active) {
        if (slot->returning || slot->reclaimed) {
            returning = true;
            g_live.answer_wait_lease_retry = true;
        } else {
            check_snap = true;
            key = slot->key;
        }
    }
    live_lock_release();

    if (!check_snap) return returning;

    xiaotai_lease_snapshot_t snap = {0};
    if (xiaotai_lease_snapshot(key, &snap) == XIAOTAI_OK &&
        (snap.returning != 0U || snap.recovering != 0U)) {
        live_lock_acquire();
        if (!g_live.ai_io_stopping && !xiaotai_quiesced() && !xiaotai_restart_pending() &&
            slot->active &&
            slot->key.id == key.id &&
            slot->key.generation == key.generation) {
            if (snap.returning != 0U) slot->returning = true;
            if (snap.recovering != 0U) {
                slot->reclaimed = true;
                slot->returning = true;
            }
            g_live.answer_wait_lease_retry = true;
            returning = true;
        }
        live_lock_release();
    }
    return returning;
}

static void request_answer_lease_owner(uint64_t gen)
{
    bool still_answering = false;
    bool ans_expired = false;
    uint8_t down = 0U;
    xiaotai_video_mode_t mode = XIAOTAI_VIDEO_OFF;
    uint64_t prev_draining = 0U;
    int64_t ans_deadline = 0;

    live_lock_acquire();
    still_answering = !g_live.ai_io_stopping &&
                      !live_sess_system_busy_locked() &&
                      g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                      !g_live.call_lease.active;
    if (still_answering) {
        ans_deadline = g_live.answer_deadline_us;
        ans_expired = ans_deadline <= 0 || live_sess_deadline_expired(ans_deadline);
        down = g_live.call_down;
        mode = g_live.call_video_mode;
        prev_draining = g_live.draining_rtc_gen;
        g_live.answer_wait_lease_retry = false;
    }
    /* The last call keeps its lease until its RTC is out. */
    const bool lease_draining = !g_live.ai_io_stopping && g_live.handover_pending && g_live.handover_gen == gen &&
                                g_live.call_lease.active && g_live.call_lease_draining_rtc_gen != 0U;
    if (lease_draining) g_live.answer_wait_lease_retry = true;
    live_lock_release();

    if (lease_draining) live_sess_arm_drain_retry_owner();
    if (!still_answering) return;
    if (ans_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        teardown_orphaned_ending_ai_owner();
        return;
    }

    if (prev_draining != 0U) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai_io_stopping && g_live.handover_pending &&
                g_live.handover_gen == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING) {
                g_live.answer_wait_lease_retry = true;
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            teardown_orphaned_ending_ai_owner();
            return;
        }
    }

    const int64_t now = xiaotai_time_us();
    const int64_t cap_dl = now + LIVE_LEASE_HANDOFF_TIMEOUT_US;
    const int64_t req_dl = ans_deadline < cap_dl ? ans_deadline : cap_dl;
    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                          (mode != XIAOTAI_VIDEO_OFF ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                          (down ? XIAOTAI_RESOURCE_SCREEN : 0U);
    const xiaotai_lease_request_t call_req = {
        .name = "call",
        .generation = gen,
        .resources = mask,
        .may_preempt = true,
        .deadline_us = req_dl,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t lerr = xiaotai_lease_request(&call_req, &key);
    if (lerr == XIAOTAI_ERR_TIMEOUT) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    if (lerr == XIAOTAI_ERR_BUSY) {
        const bool fg_returning = answer_busy_lease_returning_owner(&g_live.fg_lease);
        const bool media_returning = answer_busy_lease_returning_owner(&g_live.view_media_lease);
        if (fg_returning || media_returning) {
            live_sess_arm_drain_retry_owner();
            return;
        }
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    if (lerr != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }

    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    const bool granted = (lsnap.held == mask && lsnap.pending == 0U);
    live_lock_acquire();
    g_live.call_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = granted};
    g_live.call_lease_draining_rtc_gen = 0U;
    live_lock_release();

    if (granted) {
        live_sess_on_answer_lease_granted_owner(gen);
    }
}

void live_sess_retry_answer_lease_owner(void)
{
    uint64_t gen = 0U;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.answer_wait_lease_retry &&
        g_live.handover_pending && g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
        g_live.handover_gen == g_live.snap.call.generation) {
        gen = g_live.snap.call.generation;
    } else {
        g_live.answer_wait_lease_retry = false;
    }
    live_lock_release();
    if (gen != 0U) {
        request_answer_lease_owner(gen);
    }
}

void live_sess_start_answer_owner(uint64_t gen)
{
    uint32_t answer_ms = 0U;
    bool ring_expired = false;
    bool sys_busy = false;

    live_lock_acquire();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING && gen != g_live.snap.call.generation) {
        const unsigned slot = live_waiting_index_locked(gen);
        if (slot != LIVE_WAITING_CALLS) {
            if (live_sess_system_busy_locked()) {
                live_lock_release();
                live_sess_call_reject_action_owner(gen);
                return;
            }
            select_ring_locked(slot);
        }
    }
#endif
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    sys_busy = live_sess_system_busy_locked();
    const bool requested = g_live.wechat && g_live.snap.call.video;
    const bool use_caps = live_media_ops()->get_video_capabilities != NULL;
    const xiaotai_media_video_capabilities_t caps = g_live.caps;
    const live_sess_video_query_t query = requested ? live_media_ops()->get_preferred_video_mode : NULL;
    if (!sys_busy) {
        if (live_sess_deadline_expired(g_live.ring_deadline_us)) {
            ring_expired = true;
        } else {
            answer_ms = g_live.config.answer_timeout_ms;
        }
    }
    live_lock_release();

    if (sys_busy) {
        live_sess_call_reject_action_owner(gen);
        return;
    }
    if (ring_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
        return;
    }

    uint8_t up = 0, down = 0;
    if (requested) {
        live_video_pair(caps, true, &up, &down);
        if (!up && caps.down_mask && caps.screen_width && caps.screen_height) {
            down = (caps.down_mask & (1U << XIAOTAI_VIDEO_H264))
                       ? XIAOTAI_VIDEO_H264
                       : ((caps.down_mask & (1U << XIAOTAI_VIDEO_MJPEG)) ? XIAOTAI_VIDEO_MJPEG : 0U);
        }
    }
    const xiaotai_video_mode_t mode = use_caps ? up : live_sess_preferred_video(query);
    /* Arm independent answer deadline timer BEFORE revoking existing activity
     * or entering ANSWERING. Refusing to proceed when timer allocation fails
     * ensures TALKING can never be committed without an active deadline. */
    const int64_t ans_deadline = xiaotai_time_us() + (int64_t)answer_ms * 1000;
    uint32_t tid = 0U;
    if (xiaotai_timer_start(answer_ms, live_sess_on_answer_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }

    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen ||
        live_sess_system_busy_locked()) {
        live_lock_release();
        xiaotai_timer_cancel(tid);
        live_diag_count_stale();
        return;
    }
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    g_live.ring_deadline_us = 0;
    g_live.answer_timer_id = tid;
    g_live.answer_deadline_us = ans_deadline;
    g_live.call_down = down;
    g_live.call_video_mode = mode;
    g_live.snap.call.video = mode != XIAOTAI_VIDEO_OFF;
    g_live.call_orig_video_dir = compute_call_video_dir(mode != XIAOTAI_VIDEO_OFF, down);
    g_live.snap.call_video_dir = g_live.call_orig_video_dir;
    g_live.snap.call_mic_muted = 0U;
    g_live.snap.call_camera_off = 0U;
    g_live.snap.call_video_rotation = 0U;
    g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
    g_live.snap.no_memory = 0U;
    /* ringing stays set through incoming setup until TALKING or terminal exit. */
    g_live.snap.call.previous_released = 0U;
    g_live.snap.call.cloud_connected = 0U;
    g_live.snap.call.media_ready = 0U;
    g_live.handover_pending = true;
    g_live.handover_gen = gen;
    g_live.handover_drain_err = XIAOTAI_OK;
    /* Answer preemption immediately cancels and wipes any pending AI handoff
     * (including room password) so old handoffs never swallow answer handover. */
    const bool ai_was_ending = g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING;
    const uint64_t ai_ending_gen = g_live.snap.ai.generation;
    live_sess_clear_ai_handoff_locked();
    if (ai_was_ending) g_live.ai_handoff_cancel_biz_gen = ai_ending_gen;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    waiting_rejections_t others = {0};
    while (g_sess.waiting_count) decline_locked(&others, 0);
#endif
    live_publish_locked();
    live_lock_release();

    /* Cancel any lower-priority pending waiter before requesting call lease. */
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    send_declines_owner(&others);
#endif
    live_sess_cancel_pending_fg_owner(false);
    live_sess_cancel_pending_dial_owner(false);
    live_diag_count_handover_req();
    request_answer_lease_owner(gen);
}

static void live_session_on_handover_complete_impl(uint64_t generation, xiaotai_err_t result)
{
    bool valid = false;
    bool expired = false;
    bool needs_recheck = false;

    live_lock_acquire();
    valid = g_live.handover_pending &&
            g_live.handover_gen == generation &&
            g_live.snap.call.generation == generation &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
            (result != XIAOTAI_OK || (g_live.call_lease.active && g_live.call_lease.granted));
    if (valid) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us))) {
            expired = true;
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        } else if (result == XIAOTAI_OK && g_live.draining_rtc_gen != 0U) {
            needs_recheck = true;
        } else {
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        }
    }
    live_lock_release();

    if (!valid) {
        live_diag_count_stale();
        return;
    }
    if (expired) {
        live_sess_finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_recheck) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            /* Previous RTC is still draining; keep waiting for its CLOSED event. */
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        bool still_valid = false;
        bool late_expired = false;
        bool still_draining = false;
        live_lock_acquire();
        still_valid = g_live.handover_pending &&
                      g_live.handover_gen == generation &&
                      g_live.snap.call.generation == generation &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        if (still_valid) {
            if (g_live.snap.call.incoming != 0U &&
                (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us))) {
                late_expired = true;
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            } else if (g_live.draining_rtc_gen != 0U) {
                still_draining = true;
            } else {
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            }
        }
        live_lock_release();
        if (!still_valid) return;
        if (late_expired) {
            live_sess_finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (still_draining) return;
    }
    if (result != XIAOTAI_OK) {
        live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    live_diag_count_handover_done();
    enter_call_connecting_owner(generation);
}

void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result)
{
    if (!live_sess_enter_operation()) return;
    live_session_on_handover_complete_impl(generation, result);
    live_sess_leave_operation();
}

/* ------------------------------------------- call worker / subscribe ops */

static void call_wire_failed(void *ctx)
{
    live_lock_acquire();
    uint64_t gen = g_live.snap.call.generation;
    bool call = g_live.call_rtc_gen && (uintptr_t)g_live.call_rtc_gen == (uintptr_t)ctx;
    live_lock_release();
    if (call) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
}

static void call_subscribed_owner(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.call_rtc_gen;
    uint64_t biz_gen = g_live.snap.call.generation;
    if (!rtc || (uintptr_t)rtc != (uintptr_t)ctx || !g_live.subscribing || g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    if (!g_live.snap.call.cloud_connected || live_sess_deadline_expired(g_live.answer_deadline_us)) {
        bool connected = g_live.snap.call.cloud_connected;
        live_lock_release();
        live_sess_finish_call_owner(biz_gen, connected ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    g_live.subscribed = true;
    g_live.subscribing = false;
    const bool wechat = g_live.wechat;
    g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    g_live.snap.no_memory = 0U;
    const uint8_t down = g_live.call_down;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const bool portrait = live_local_portrait();
#endif
    const xiaotai_video_mode_t video = g_live.call_video_mode;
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
    if (g_live.snap.call.generation == biz_gen && g_live.call_rtc_gen == rtc) {
        g_live.snap.call.media_ready = 1U;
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
    bool match = !g_live.ai_io_stopping && g_live.call_rtc_gen == op->rtc_gen && g_live.subscribing;
    live_lock_release();
    return match;
}

static uint16_t next_voip_video_pull_seq(void)
{
    live_lock_acquire();
    uint16_t seq = (uint16_t)(g_live.voip_video_pull_seq + 1U);
    if (seq == 0U) seq = 1U;
    g_live.voip_video_pull_seq = seq;
    live_lock_release();
    return seq;
}

void live_sess_call_exec_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    if (op->kind == LIVE_CALL_INFO) {
        call_info_worker(op);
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

/* ------------------------------------------- VoIP & device dial / signals */

static void voip_owner(const xiaotai_cloud_service_voip_signal *sig)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || !sig->online_gen || sig->online_gen != g_live.online_gen ||
        sig->ref.opaque[0] != sig->online_gen || !sig->ref.opaque[1]) {
        live_lock_release();
        return;
    }
    /* A peer terminal event also frees its cloud slot. Do not carry that
     * retry into the next invitation while BUSINESS remains occupied. */
    for (unsigned i = 0; i < 2; ++i) {
        live_sess_voip_rejection_t *pending = &g_sess.reject_pending[i];
        if (!pending->session) continue;
        if (pending->ref.opaque[0] != sig->online_gen ||
            (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED &&
             !memcmp(&pending->ref, &sig->ref, sizeof sig->ref)))
            *pending = (live_sess_voip_rejection_t){0};
    }
    const uint64_t gen = g_live.snap.call.generation;
    const uint8_t state = g_live.snap.call.state;
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING) {
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
            if (!memcmp(&sig->ref, &g_sess.waiting[i].voip.ref, sizeof sig->ref)) {
                live_lock_release();
                return;
            }
        }
#endif
        if (sig->attempt || !memcmp(&sig->ref, &g_live.last_incoming, sizeof sig->ref) ||
            !memcmp(&sig->ref, &g_live.voip_ref, sizeof sig->ref)) {
            live_lock_release();
            return;
        }
        g_live.last_incoming = sig->ref;
        live_sess_voip_rejection_t invitation = {g_live.cloud_session, g_live.cloud_ops.voip_reject, sig->ref,
                                                 XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED};
        if (live_sess_system_busy_locked()) {
            live_lock_release();
            invitation.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
            reject_voip_owner(invitation);
            return;
        }
        const bool busy = state != XIAOTAI_UI_CALL_IDLE;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (busy && wait_for_answer_locked(NULL, &invitation, sig->name, sig->video)) {
            live_lock_release();
            return;
        }
#endif
        const uint64_t incoming = live_alloc_gen_locked();
        uint32_t timer;
        if (busy || xiaotai_timer_start(g_live.config.ring_timeout_ms, on_ring_timeout,
                                        (void *)(uintptr_t)incoming, &timer)) {
            if (busy) {
                ++g_live.snap.call.busy_rejects;
                g_live.snap.call.second_reason = XIAOTAI_UI_BUSY_REJECT;
                live_publish_locked();
            }
            live_lock_release();
            invitation.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
            reject_voip_owner(invitation);
            return;
        }
        g_live.ring_timer_id = timer;
        g_live.ring_deadline_us = xiaotai_time_us() + (int64_t)g_live.config.ring_timeout_ms * 1000;
        g_sess.outgoing = (live_sess_voip_attempt_t){0};
        g_live.confirmed = false;
        g_live.wechat = true;
        g_live.call_online = sig->online_gen;
        g_live.call_room[0] = g_live.call_peer_id[0] = 0;
        g_sess.incoming = invitation;
        g_live.voip_ref = sig->ref;
        g_live.call_talked = false;
        g_live.call_contact_index_valid = false;
        g_live.call_contact_index = 0U;
        g_live.snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .incoming = 1,
                                               .generation = incoming, .ringing = 1, .video = sig->video};
        g_live.snap.no_memory = 0U;
        g_live.snap.call_is_wechat = 1U;
        g_live.snap.call_mic_muted = 0U;
        g_live.snap.call_camera_off = 0U;
        g_live.snap.call_video_rotation = 0U;
        g_live.snap.call_video_dir = sig->video ? XIAOTAI_UI_CALL_VIDEO_SENDRECV : XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.call_orig_video_dir = g_live.snap.call_video_dir;
        live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, sig->name);
        live_publish_locked();
        live_lock_release();
        return;
    }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED) {
        for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
            if (memcmp(&sig->ref, &g_sess.waiting[i].voip.ref, sizeof sig->ref)) continue;
            xiaotai_timer_cancel(take_waiting_locked(i).timer);
            live_publish_locked();
            live_lock_release();
            return;
        }
    }
#endif
    const bool inflight_wx = g_live.ai_handoff_target_inflight && !g_live.snap.call.incoming &&
                             state == XIAOTAI_UI_CALL_DIALING && sig->attempt != 0U && sig->attempt == gen;
    if (!g_live.wechat || g_live.call_online != sig->online_gen ||
        (!inflight_wx && sig->attempt != g_sess.outgoing.attempt) ||
        (g_live.voip_ref.opaque[1] && memcmp(&sig->ref, &g_live.voip_ref, sizeof sig->ref))) {
        live_lock_release();
        return;
    }
    if (inflight_wx && g_sess.outgoing.attempt == 0U && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.voip_cancel) {
        g_sess.outgoing = (live_sess_voip_attempt_t){g_live.cloud_session, g_live.cloud_ops.voip_cancel, gen};
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && state == XIAOTAI_UI_CALL_DIALING) {
        if (live_sess_system_busy_locked()) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_LOCAL_HANGUP, true);
            return;
        }
        if (live_sess_deadline_expired(g_live.answer_deadline_us)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (restart_answer_locked(gen, WECHAT_STAGE_MS)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        if (!sig->video) {
            g_live.snap.call.video = 0;
            g_live.call_video_mode = XIAOTAI_VIDEO_OFF;
            g_live.call_down = 0;
            g_live.call_orig_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
            g_live.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
        }
        g_live.voip_ref = sig->ref;
        g_live.peer_answered = true;
        g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
        live_publish_locked();
        live_lock_release();
        const xiaotai_err_t drain_err = live_sess_recheck_draining_rtc_owner();
        if (drain_err == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai_io_stopping && g_live.snap.call.generation == gen &&
                g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING) {
                g_live.voip_access_retry_pending = true;
                g_live.voip_access_retry_gen = gen;
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
        } else if (drain_err != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, true);
        } else {
            enter_call_connecting_owner(gen);
        }
        return;
    }
    live_lock_release();
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_CANCEL, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_REJECT, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ENDED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_HANGUP, true);
}

void live_voip_signal(const xiaotai_cloud_service_voip_signal *sig)
{
    if (!sig || !live_sess_enter_operation()) return;
    voip_owner(sig);
    live_sess_leave_operation();
}

/* The contact book may change while a dial waits for the previous lease. */
void live_sess_remember_dial_locked(uint64_t gen, const char *peer, bool video)
{
    g_live.dial_target.generation = gen;
    g_live.dial_target.video = video;
    live_copy_utf8(g_live.dial_target.peer, sizeof g_live.dial_target.peer, peer);
}

void live_sess_update_dial_video(uint64_t gen, bool video)
{
    live_lock_acquire();
    if (g_live.dial_target.generation == gen) g_live.dial_target.video = video;
    live_lock_release();
}

void live_sess_publish_dial_failure(uint64_t gen)
{
    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    g_live.snap.call = (xiaotai_ui_call_t){
        .generation = gen, .state = XIAOTAI_UI_CALL_IDLE, .end_reason = XIAOTAI_UI_CLOUD_FAILED};
    g_live.snap.call_is_wechat = 0U;
    g_live.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
    g_live.snap.no_memory = 0U;
    if (gen && gen == g_live.dial_target.generation) {
        live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, g_live.dial_target.peer);
        g_live.snap.call.video = g_live.dial_target.video;
    }
    live_publish_locked();
    live_lock_release();
}

/* Both UI and voice dials reserve the same completion slot before publishing DIALING. */
void live_sess_queue_dial_owner(live_ai_io_op_t *op, uint32_t timeout)
{
    const uint64_t gen = op->biz_gen;
    uint32_t tid;
    xiaotai_err_t err = xiaotai_timer_start(timeout, live_sess_on_answer_timeout, (void *)(uintptr_t)gen, &tid);
    if (!err) {
        live_lock_acquire();
        const bool current = !g_live.ai_io_stopping && g_live.snap.call.generation == gen &&
                             g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING;
        if (current) g_live.answer_timer_id = tid;
        live_lock_release();
        if (current) err = live_sess_enqueue_ai_io(op);
        else {
            xiaotai_timer_cancel(tid);
            err = XIAOTAI_ERR_INVALID_STATE;
        }
    }
    xiaotai_live_wipe(op, sizeof *op);
    if (err) {
        live_lock_acquire();
        g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    } else {
        live_sess_arm_drain_retry_owner();
    }
}

void live_sess_continue_dial_with_lease_owner(uint64_t gen, uint64_t book_gen, uint16_t index, uint8_t action)
{
    const bool wechat = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
    if (cancel_busy) live_sess_arm_drain_retry_owner();
    bool video = action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    char peer_id[65] = {0};
    char peer_name[65] = {0};
    xiaotai_cloud_service_voip_contact contact = {0};
    xiaotai_cloud_service_wechat_ref opaque_ref = {0};
    bool use_opaque_ref = false;
    bool use_legacy_contact = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        g_live.snap.ai.state || g_live.snap.room.state || g_live.snap.view.state || g_live.view_passive ||
        g_live.view_closing || g_live.view_waiting_drain ||
        g_live.snap.contacts_generation == 0U || book_gen != g_live.snap.contacts_generation ||
        (!wechat && index >= g_live.snap.device_count) || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        /* The dial waited for the old link and the contacts went away meanwhile. */
        const bool lost_contacts = !g_live.ai_io_stopping && !live_sess_system_busy_locked() &&
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                                   book_gen != g_live.snap.contacts_generation;
        live_lock_release();
        live_sess_lease_release_owner(&g_live.call_lease);
        if (lost_contacts) live_sess_publish_dial_failure(gen);
        return;
    }
    if (wechat) {
        const bool any_wechat = g_live.snap.wechat_count > 0U || g_live.has_wechat || g_live.wechat_entry_count > 0U;
        if (!any_wechat && index == 0U) {
            g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                                    : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
            live_publish_locked();
            live_lock_release();
            live_sess_lease_release_owner(&g_live.call_lease);
            return;
        }
        if (index < g_live.wechat_entry_count) {
            const live_wechat_entry_t *w = &g_live.wechats[index];
            if (w->has_opaque_ref) {
                opaque_ref = w->opaque_ref;
                use_opaque_ref = true;
            } else if (w->legacy_first) {
                contact = g_live.first_wechat;
                use_legacy_contact = true;
            }
            live_copy_utf8(peer_name, sizeof peer_name, w->display_name);
        } else if (index == 0U && g_live.has_wechat) {
            contact = g_live.first_wechat;
            use_legacy_contact = true;
            live_copy_utf8(peer_name, sizeof peer_name, contact.name);
        } else {
            live_lock_release();
            live_sess_lease_release_owner(&g_live.call_lease);
            live_sess_publish_dial_failure(gen);
            return;
        }
    } else {
        memcpy(peer_id, g_live.devices[index].id, sizeof peer_id);
        memcpy(peer_name, g_live.devices[index].name, sizeof peer_name);
    }
    const uint64_t online = g_live.online_gen;
    const bool use_caps = live_media_ops()->get_video_capabilities != NULL;
    const xiaotai_media_video_capabilities_t caps = g_live.caps;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    const live_sess_video_query_t query = video ? live_media_ops()->get_preferred_video_mode : NULL;
    live_lock_release();

    if (cancel_busy) {
        xiaotai_live_wipe(&contact, sizeof contact);
        live_sess_lease_release_owner(&g_live.call_lease);
        live_sess_publish_dial_failure(gen);
        return;
    }

    uint8_t up = 0, down = 0;
    if (video) live_video_pair(caps, true, &up, &down);
    const xiaotai_video_mode_t mode = use_caps ? up : live_sess_preferred_video(query);
    video = mode != XIAOTAI_VIDEO_OFF;
    live_sess_update_dial_video(gen, video);

    /* Share the AI handoff dial worker and its durable owner completion slot. */
    live_lock_acquire();
    if (!has_cloud || !cops.rtc_start || g_live.ai_io_stopping ||
        g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending ||
        (wechat && (!online || !cops.voip_cancel ||
                    !(use_opaque_ref ? cops.voip_call_by_ref != NULL : use_legacy_contact && cops.voip_call)))) {
        live_lock_release();
        xiaotai_live_wipe(&contact, sizeof contact);
        live_sess_lease_release_owner(&g_live.call_lease);
        live_sess_publish_dial_failure(gen);
        return;
    }
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    g_live.confirmed = false;
    g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
    g_live.wechat = wechat;
    g_live.call_online = online;
    g_live.call_down = down;
    g_live.call_video_mode = mode;
    g_live.call_orig_video_dir = compute_call_video_dir(video, down);
    g_live.call_talked = false;
    g_live.call_contact_index = index;
    g_live.call_contact_index_valid = true;
    g_live.call_rtc_gen = 0U;
    g_live.snap.no_memory = 0U;
    g_live.snap.call = (xiaotai_ui_call_t){
        .generation = gen,
        .state = XIAOTAI_UI_CALL_DIALING,
        .incoming = 0U,
        .ringing = 0U,
        .video = video ? 1U : 0U,
        .previous_released = 1U,
    };
    g_live.snap.call_is_wechat = wechat ? 1U : 0U;
    g_live.snap.call_mic_muted = 0U;
    g_live.snap.call_camera_off = 0U;
    g_live.snap.call_video_rotation = 0U;
    g_live.snap.call_video_dir = g_live.call_orig_video_dir;
    live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, peer_name[0] ? peer_name : peer_id);
    memcpy(g_live.call_peer_id, peer_id, sizeof g_live.call_peer_id);
    g_live.call_room[0] = '\0';
    g_live.ai_handoff_target_inflight = true;
    uint32_t timeout = g_live.config.ring_timeout_ms;
    g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    live_publish_locked();
    live_lock_release();

    live_ai_io_op_t op = {
        .kind = LIVE_CALL_DIAL, .biz_gen = gen, .online_gen = online, .cs = cs, .cops = cops,
        .wechat = wechat, .video = video,
        .dir = down ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV :
               video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO,
    };
    op.handoff.has_opaque_ref = use_opaque_ref;
    op.handoff.opaque_ref = opaque_ref;
    op.handoff.wechat_contact = contact;
    memcpy(op.handoff.peer_id, peer_id, sizeof peer_id);
    xiaotai_live_wipe(&contact, sizeof contact);
    live_sess_queue_dial_owner(&op, timeout);
}

void live_sess_start_dial_owner(uint64_t book_gen, uint16_t index, uint8_t action)
{
    const bool wechat = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
    if (cancel_busy) live_sess_arm_drain_retry_owner();
    bool video = action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;

    live_lock_acquire();
    if (g_live.ai_io_stopping || live_sess_system_busy_locked() ||
        g_live.snap.ai.state || g_live.snap.room.state ||
        g_live.pending_fg.lease.active || g_live.pending_dial.active ||
        g_live.snap.contacts_generation == 0U || book_gen != g_live.snap.contacts_generation ||
        (!wechat && index >= g_live.snap.device_count) || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    if (wechat) {
        const bool any_wechat = g_live.snap.wechat_count > 0U || g_live.has_wechat || g_live.wechat_entry_count > 0U;
        if (!any_wechat && index == 0U) {
            g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                                    : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
            live_publish_locked();
            live_lock_release();
            return;
        }
        const bool valid_idx = (index < g_live.wechat_entry_count) || (index == 0U && g_live.has_wechat);
        if (!valid_idx) {
            live_lock_release();
            return;
        }
    }
    const bool call_lease_busy = g_live.call_lease.active;
    const bool use_caps = live_media_ops()->get_video_capabilities != NULL;
    const xiaotai_media_video_capabilities_t caps = g_live.caps;
    const uint64_t gen = live_alloc_gen_locked();
    const char *peer;
    if (!wechat) {
        const live_device_entry_t *device = &g_live.devices[index];
        peer = device->name[0] ? device->name : device->id;
    } else if (index < g_live.wechat_entry_count) {
        peer = g_live.wechats[index].display_name;
    } else {
        peer = g_live.first_wechat.name;
    }
    live_sess_remember_dial_locked(gen, peer, video);
    const live_sess_video_query_t query = video ? live_media_ops()->get_preferred_video_mode : NULL;
    live_lock_release();

    if (cancel_busy || call_lease_busy) {
        live_sess_publish_dial_failure(gen);
        return;
    }

    uint8_t up = 0, down = 0;
    if (video) live_video_pair(caps, true, &up, &down);
    const xiaotai_video_mode_t mode = use_caps ? up : live_sess_preferred_video(query);
    video = mode != XIAOTAI_VIDEO_OFF;
    live_sess_update_dial_video(gen, video);
    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                          (video ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                          (down ? XIAOTAI_RESOURCE_SCREEN : 0U);
    const xiaotai_lease_request_t call_req = {
        .name = "call",
        .generation = gen,
        .resources = mask,
        .may_preempt = true,
        .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key = {0};
    if (xiaotai_lease_request(&call_req, &key) != XIAOTAI_OK) {
        live_sess_publish_dial_failure(gen);
        return;
    }
    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK) {
        live_sess_publish_dial_failure(gen);
        return;
    }
    const bool granted = (lsnap.held == mask && lsnap.pending == 0U);
    live_lock_acquire();
    g_live.call_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = granted};
    g_live.call_lease_draining_rtc_gen = 0U;
    if (!granted) {
        g_live.pending_dial = (live_pending_dial_t){
            .active = true,
            .biz_gen = gen,
            .book_gen = book_gen,
            .index = index,
            .action = action,
        };
        live_publish_locked();
    }
    live_lock_release();

    if (granted) {
        live_sess_continue_dial_with_lease_owner(gen, book_gen, index, action);
    }
}

void live_sess_call_reject_action_owner(uint64_t generation)
{
    char room[64] = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool match = false;
    live_lock_acquire();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    const unsigned slot = live_waiting_index_locked(generation);
    if (slot != LIVE_WAITING_CALLS) {
        waiting_rejections_t rejected = {0};
        decline_locked(&rejected, slot);
        live_publish_locked();
        live_lock_release();
        send_declines_owner(&rejected);
        return;
    }
#endif
    if (g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING && g_live.snap.call.generation == generation) {
        match = true;
        memcpy(room, g_live.call_room, sizeof room);
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    live_sess_add_call_notice(LIVE_NOTICE_REJECT, cs, cops.call_reject, room);
    /* Rejecting a RINGING call leaves any existing activity untouched. */
    live_sess_finish_call_owner(generation, XIAOTAI_UI_LOCAL_REJECT, false);
    live_sess_start_call_notices();
}

void live_sess_call_hangup_action_owner(uint64_t generation)
{
    char room[64] = {0};
    bool match = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *) = NULL;
    live_lock_acquire();
    const uint8_t state = g_live.snap.call.state;
    if (g_live.snap.call.generation == generation &&
        state != XIAOTAI_UI_CALL_IDLE && state != XIAOTAI_UI_CALL_RINGING) {
        match = true;
        memcpy(room, g_live.call_room, sizeof room);
        cs = g_live.cloud_session;
        if (state == XIAOTAI_UI_CALL_DIALING) {
            tell = g_live.cloud_ops.call_cancel;
        } else if (!g_live.wechat && g_live.snap.call.incoming && !g_live.snap.call.cloud_connected &&
                   (state == XIAOTAI_UI_CALL_ANSWERING || state == XIAOTAI_UI_CALL_CONNECTING)) {
            /* Before RTC connects, decline the invitation but keep the primary END slot. */
            tell = g_live.cloud_ops.call_reject;
        } else {
            tell = g_live.cloud_ops.call_hangup;
        }
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    live_sess_add_call_notice(LIVE_NOTICE_END, cs, tell, room);
    live_sess_finish_call_owner(generation, XIAOTAI_UI_LOCAL_HANGUP, true);
    live_sess_start_call_notices();
}

void live_sess_call_mic_toggle_action_owner(uint64_t generation)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    live_sess_toggle_inputs_owner(generation, false);
#else
    bool match = false;
    bool next_muted = false;
    uint64_t rtc_gen = 0U;
    const xiaotai_live_media_ops_t *mops = NULL;
    live_lock_acquire();
    if (g_live.snap.call.generation == generation &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING) {
        match = true;
        next_muted = g_live.snap.call_mic_muted == 0U;
        rtc_gen = g_live.call_rtc_gen;
        mops = live_media_ops();
    }
    live_lock_release();
    if (!match) {
        live_diag_count_stale();
        return;
    }
    if (rtc_gen != 0U && mops && mops->set_capture) {
        const xiaotai_media_status_t st = mops->set_capture(rtc_gen, !next_muted);
        if (st != XIAOTAI_MEDIA_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "call mic toggle failed: gen=%llu st=%d",
                         (unsigned long long)generation, (int)st);
            return;
        }
    }
    live_lock_acquire();
    if (g_live.snap.call.generation == generation &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING) {
        g_live.snap.call_mic_muted = next_muted ? 1U : 0U;
        live_publish_locked();
    }
    live_lock_release();
#endif
}

void live_sess_call_camera_toggle_action_owner(uint64_t generation)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    live_sess_toggle_inputs_owner(generation, true);
#else
    live_lock_acquire();
    if (g_live.snap.call.generation != generation ||
        g_live.snap.call.state != XIAOTAI_UI_CALL_TALKING ||
        g_live.snap.call.video == 0U) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    const bool next_off = g_live.snap.call_camera_off == 0U;
    g_live.snap.call_camera_off = next_off ? 1U : 0U;
    if (next_off) {
        g_live.snap.call_video_dir =
            (g_live.call_orig_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV)
                ? XIAOTAI_UI_CALL_VIDEO_RECVONLY
                : XIAOTAI_UI_CALL_VIDEO_NONE;
    } else {
        g_live.snap.call_video_dir = g_live.call_orig_video_dir;
    }
    live_publish_locked();
    live_lock_release();
#endif
}

void live_sess_call_video_rotate_action_owner(uint64_t generation)
{
    live_lock_acquire();
    if (g_live.snap.call.generation != generation ||
        g_live.snap.call.state != XIAOTAI_UI_CALL_TALKING ||
        (g_live.snap.call.video == 0U && g_live.call_down == 0U)) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    g_live.snap.call_video_rotation = (uint8_t)((g_live.snap.call_video_rotation + 1U) & 3U);
    live_publish_locked();
    live_lock_release();
}

static void record_dial_end_locked(const xiaotai_cloud_service_call_signal *sig, xiaotai_ui_call_reason_t reason)
{
    /* Keep the first reason per room. Duplicate deliveries must not evict another candidate. */
    for (unsigned i = 0; i < LIVE_DIAL_END_CAP; ++i) {
        if (!strcmp(g_live.dial_ends[i].room, sig->room_id)) return;
    }
    live_dial_end_t *end = &g_live.dial_ends[g_live.next_dial_end];
    end->generation = g_live.snap.call.generation;
    end->online_gen = sig->online_generation;
    end->reason = reason;
    live_copy_utf8(end->room, sizeof end->room, sig->room_id);
    g_live.next_dial_end = (g_live.next_dial_end + 1U) % LIVE_DIAL_END_CAP;
}

static void live_session_on_call_signal_impl(const xiaotai_cloud_service_call_signal *sig)
{
    live_sess_flush_pending_view_io_owner();
    if (!sig) return;

    live_lock_acquire();
    if (!g_live.registered || g_live.online_gen == 0U || sig->online_generation != g_live.online_gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL) {
        for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
            const live_waiting_call_t *item = &g_sess.waiting[i];
            if (item->wechat || strcmp(item->room, sig->room_id)) continue;
            xiaotai_timer_cancel(take_waiting_locked(i).timer);
            live_publish_locked();
            live_lock_release();
            return;
        }
    }
#endif
    if (g_live.wechat && sig->kind != XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        live_lock_release();
        return;
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        if (live_sess_system_busy_locked()) {
            xiaotai_cloud_service_session *cs = g_live.cloud_session;
            xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
            live_lock_release();
            live_sess_add_call_notice(LIVE_NOTICE_REJECT, cs, cops.call_reject, sig->room_id);
            live_sess_start_call_notices();
            return;
        }
        if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            /* Deduplicate repeated notices for the same room + caller. */
            if (strcmp(g_live.call_room, sig->room_id) == 0 && strcmp(g_live.call_peer_id, sig->caller_id) == 0) {
                live_lock_release();
                live_diag_count_dup_ring();
                return;
            }
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
            for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
                const live_waiting_call_t *item = &g_sess.waiting[i];
                if (!item->wechat && !strcmp(item->room, sig->room_id) && !strcmp(item->peer, sig->caller_id)) {
                    live_lock_release();
                    live_diag_count_dup_ring();
                    return;
                }
            }
            if (wait_for_answer_locked(sig, NULL, NULL, false)) {
                live_lock_release();
                return;
            }
#endif
            /* Second distinct incoming call: auto BUSY_REJECT, keep primary untouched! */
            ++g_live.snap.call.busy_rejects;
            g_live.snap.call.second_reason = XIAOTAI_UI_BUSY_REJECT;
            xiaotai_cloud_service_session *cs = g_live.cloud_session;
            xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
            live_publish_locked();
            live_lock_release();
            live_sess_add_call_notice(LIVE_NOTICE_REJECT, cs, cops.call_reject, sig->room_id);
            live_sess_start_call_notices();
            return;
        }

        /* Fresh incoming call while call state is IDLE. Arm the ring timeout
         * timer FIRST; never enter RINGING without an active deadline timer. */
        const uint64_t gen = live_alloc_gen_locked();
        const uint32_t ring_ms = g_live.config.ring_timeout_ms;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        const int64_t ring_deadline = xiaotai_time_us() + (int64_t)ring_ms * 1000;
        uint32_t tid = 0U;
        if (xiaotai_timer_start(ring_ms, on_ring_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
            live_sess_add_call_notice(LIVE_NOTICE_REJECT, cs, cops.call_reject, sig->room_id);
            live_sess_start_call_notices();
            return;
        }

        live_lock_acquire();
        if (!g_live.registered || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            xiaotai_timer_cancel(tid);
            return;
        }
        g_live.ring_timer_id = tid;
        g_live.ring_deadline_us = ring_deadline;
        g_live.wechat = false;
        g_live.call_rtc_gen = 0U;
        g_live.call_talked = false;
        g_live.call_contact_index_valid = false;
        g_live.call_contact_index = 0U;
        g_live.snap.call = (xiaotai_ui_call_t){
            .generation = gen,
            .talking_s = 0U,
            .busy_rejects = 0U,
            .state = XIAOTAI_UI_CALL_RINGING,
            .end_reason = XIAOTAI_UI_REASON_NONE,
            .second_reason = XIAOTAI_UI_REASON_NONE,
            .incoming = 1U,
            .ringing = 1U,
            .video = 0U,
            .previous_released = 0U,
            .cloud_connected = 0U,
            .media_ready = 0U,
        };
        g_live.snap.no_memory = 0U;
        g_live.snap.call_is_wechat = 0U;
        g_live.snap.call_mic_muted = 0U;
        g_live.snap.call_camera_off = 0U;
        g_live.snap.call_video_rotation = 0U;
        g_live.snap.call_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.call_orig_video_dir = g_live.snap.call_video_dir;
        live_copy_utf8(g_live.call_room, sizeof g_live.call_room, sig->room_id);
        live_copy_utf8(g_live.call_peer_id, sizeof g_live.call_peer_id, sig->caller_id);
        resolve_peer_name_locked(sig->caller_id, g_live.snap.call.peer);
        live_publish_locked();
        live_lock_release();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED) {
        if (live_sess_system_busy_locked()) {
            live_lock_release();
            return;
        }
        bool match = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING && !g_live.peer_answered &&
                     sig->room_id[0] && !strcmp(g_live.call_room, sig->room_id);
        uint64_t gen = g_live.snap.call.generation;
        live_lock_release();
        if (match) device_answer_owner(gen);
        return;
    }

    const uint8_t state = g_live.snap.call.state;
    const bool same_call = state != XIAOTAI_UI_CALL_IDLE && g_live.call_room[0] && sig->room_id[0] &&
                           !strcmp(g_live.call_room, sig->room_id);
    const bool reject = sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
    const bool cancel = sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
    const bool room_cancel = sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
    const xiaotai_ui_call_reason_t reason = reject ? XIAOTAI_UI_PEER_REJECT :
                                            cancel ? XIAOTAI_UI_PEER_CANCEL : XIAOTAI_UI_PEER_HANGUP;
    if ((reject || cancel || room_cancel) && state == XIAOTAI_UI_CALL_DIALING && !g_live.snap.call.incoming &&
        !g_live.call_room[0] && sig->room_id[0] && g_live.call_online == sig->online_generation &&
        (g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending)) {
        record_dial_end_locked(sig, reason);
        live_lock_release();
        return;
    }
    if (reject || cancel || (room_cancel && same_call)) {
        const uint64_t gen = g_live.snap.call.generation;
        live_lock_release();
        if (!same_call || (reject && state != XIAOTAI_UI_CALL_DIALING)) {
            live_diag_count_stale();
            return;
        }
        live_sess_finish_call_owner(gen, reason, state != XIAOTAI_UI_CALL_RINGING);
        return;
    }

    if (room_cancel) {
        bool match = g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE &&
                     g_live.active_room.id[0] != '\0' &&
                     strcmp(g_live.active_room.id, sig->room_id) == 0;
        bool recorded = false;
        if (!match && sig->room_id[0] != '\0') {
            bool teardown_now = false;
            recorded = live_sess_record_room_closed_if_inflight_locked(sig->room_id, &teardown_now);
            if (recorded && teardown_now) match = true;
        }
        live_lock_release();
        if (match) (void)live_sess_teardown_fg_activity_owner();
        else if (!recorded) live_diag_count_stale();
        return;
    }

    live_lock_release();
}

void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig)
{
    if (!live_sess_enter_operation()) return;
    live_session_on_call_signal_impl(sig);
    live_sess_leave_operation();
}

bool live_sess_call_on_rtc_event_locked(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!(g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
          g_live.call_rtc_gen != 0U &&
          g_live.call_rtc_gen == ev->generation)) {
        return false;
    }
    const uint64_t biz_gen = g_live.snap.call.generation;
    const uint8_t state = g_live.snap.call.state;
    const bool incoming = g_live.snap.call.incoming != 0U;
    const bool expired = (incoming || g_live.wechat) && state == XIAOTAI_UI_CALL_CONNECTING &&
                         (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us));
    const bool has_acc = g_live.call_has_access;
    const xiaotai_cloud_service_access_ref ref = g_live.call_access_ref;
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
                if (g_live.call_rtc_gen == ev->generation) g_sess.incoming = (live_sess_voip_rejection_t){0};
                live_lock_release();
            }
        }
        return true;
    }
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
        if (state == XIAOTAI_UI_CALL_CONNECTING || state == XIAOTAI_UI_CALL_DIALING) {
            bool late_expired = false, timer_failed = false;
            live_lock_acquire();
            if (!g_live.ai_io_stopping && g_live.snap.call.generation == biz_gen &&
                g_live.call_rtc_gen == ev->generation &&
                g_live.snap.call.state == state) {
                if ((incoming || g_live.wechat) &&
                    (g_live.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.answer_deadline_us))) {
                    late_expired = true;
                } else if (g_live.wechat && !g_live.snap.call.cloud_connected &&
                           restart_answer_locked(biz_gen, WECHAT_STAGE_MS)) {
                    timer_failed = true;
                } else {
                    g_live.snap.call.cloud_connected = 1U;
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
    uint64_t gen = g_live.snap.call.generation;
    bool match = g_live.call_rtc_gen == ev->generation && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                 !g_live.wechat && !g_live.peer_confirmed && room[0] && !strcmp(room, g_live.call_room);
    if (match) {
        g_live.peer_confirmed = true;
        if (g_live.confirm_timer_id) xiaotai_timer_cancel(g_live.confirm_timer_id);
        g_live.confirm_timer_id = 0;
    }
    live_lock_release();
    if (match) {
        XIAOTAI_LOGI(LIVE_TAG, "call rx 0x2000");
        device_answer_owner(gen);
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
    const bool wx = g_live.wechat;
    const bool confirm = wx && g_live.call_rtc_gen == ev->generation && g_live.snap.call.cloud_connected &&
                         g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING && !g_live.confirmed;
    const uint64_t gen = g_live.snap.call.generation;
    if (confirm) g_live.confirmed = true;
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
