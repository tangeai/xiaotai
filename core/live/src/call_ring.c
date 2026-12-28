// SPDX-License-Identifier: MIT
/* Incoming offers, waiting queue, acceptance and terminal cleanup. */
#include "call_internal.h"
#include "live_local_runtime.h"

#include <string.h>
#include "xiaotai/port/log.h"

uint64_t live_next_prompt_generation(void)
{
    static uint64_t generation; /* Never rewind on business reset or rebind. */
    return ++generation;
}

/* Only the owner (or quiesced reset) controls playback. Keep media calls
 * outside live_lock. Selecting a waiting invitation keeps the current tone. */
void live_ring_stop_owner(void)
{
    live_lock_acquire();
    const live_ring_t ring = g_live.call.ring;
    g_live.call.ring = (live_ring_t){0};
    live_lock_release();
    if (!ring.prompt) return;
    if (ring.session) (void)ring.mix_cancel(ring.session, ring.prompt);
    else (void)ring.prompt_cancel(ring.prompt);
}

void live_ring_start_owner(void)
{
    live_lock_acquire();
    const uint8_t state = live_snap_locked()->call.state;
    const uint64_t session = g_live.media_gen;
    const bool outgoing = state == XIAOTAI_UI_CALL_DIALING && !session &&
                          g_live.call.peer == CALL_PEER_WAITING && g_live.call.lease.granted;
    const bool start = !g_live.ai.io_stopping && !g_live.call.ring.prompt &&
                       (state == XIAOTAI_UI_CALL_RINGING || outgoing);
    if (!start) {
        live_lock_release();
        return;
    }
    /* The local worker owns the pipeline through its final close, including
     * in-flight prepare and BUSY retries. Resume only after lease release. */
    if (!session && live_watch_owned_locked()) {
        live_watch_relinquish_owner();
        live_lock_release();
        live_local_tick();
        return;
    }
    const xiaotai_live_media_ops_t *media = live_media_ops();
    live_ring_t ring = {.session = session};
    if (session) ring.mix_cancel = media->mix_cancel;
    else ring.prompt_cancel = media->prompt_cancel;
    xiaotai_media_status_t (*mix_start)(uint64_t, uint64_t, uint32_t, uint32_t) = media->mix_start;
    xiaotai_media_status_t (*prompt_start)(uint64_t, uint32_t, const xiaotai_media_prompt_options_t *) =
        media->prompt_start;
    live_lock_release();

    ring.prompt = live_next_prompt_generation();
    xiaotai_media_status_t rc;
    if (session) {
        if (!mix_start || !ring.mix_cancel) return;
        rc = mix_start(session, ring.prompt, XIAOTAI_MEDIA_PROMPT_RINGTONE, 0);
    } else {
        if (!prompt_start || !ring.prompt_cancel) return;
        const xiaotai_media_prompt_options_t opts = {.repeat_count = 0, .min_volume_pct = 0};
        const uint32_t asset = outgoing ? XIAOTAI_MEDIA_PROMPT_RINGBACK : XIAOTAI_MEDIA_PROMPT_RINGTONE;
        rc = prompt_start(ring.prompt, asset, &opts);
    }
    if (rc != XIAOTAI_MEDIA_OK) return; /* A missing speaker must not block calls. */
    live_lock_acquire();
    g_live.call.ring = ring;
    live_lock_release();
}

void live_sess_cancel_call_timers_locked(void)
{
    if (g_live.call.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.call.ring_timer_id);
        g_live.call.ring_timer_id = 0U;
    }
    xiaotai_timer_cancel(g_live.call.link_timer_id);
    g_live.call.link_timer_id = 0U;
    g_live.call.link_deadline_us = 0;
    if (g_live.call.answer_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.call.answer_timer_id);
        g_live.call.answer_timer_id = 0U;
    }
    if (g_live.call.confirm_timer_id) xiaotai_timer_cancel(g_live.call.confirm_timer_id);
    g_live.call.confirm_timer_id = 0;
    g_live.call.peer = CALL_PEER_WAITING;
    g_live.call.subscription = CALL_SUB_IDLE;
    g_live.call.ring_deadline_us = 0;
    g_live.call.answer_deadline_us = 0;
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
    for (unsigned i = 0; i < LIVE_REJECT_CAP; ++i)
        if (g_sess.reject_pending[i].session) return true;
    return false;
}

static bool same_rejection(const live_sess_voip_rejection_t *a, const live_sess_voip_rejection_t *b)
{
    return a->session == b->session && a->reason == b->reason &&
           !memcmp(&a->ref, &b->ref, sizeof a->ref);
}

void live_sess_expire_rejections_locked(void)
{
    for (unsigned i = 0; i < LIVE_REJECT_CAP; ++i) {
        if (g_sess.reject_pending[i].session && live_sess_deadline_expired(g_sess.reject_deadline_us[i])) {
            g_sess.reject_pending[i] = (live_sess_voip_rejection_t){0};
            XIAOTAI_LOGW(LIVE_TAG, "invitation rejection expired");
        }
    }
}

/* A cancelled slot can be reused during HTTP. An old completion must never
 * retire its replacement. Only BUSY needs another pass on the same worker. */
bool live_sess_retry_rejection_worker(unsigned i)
{
    live_lock_acquire();
    live_sess_expire_rejections_locked();
    const live_sess_voip_rejection_t op = g_sess.reject_pending[i];
    live_lock_release();
    if (!op.session) return false;
    if (op.reject(op.session, op.ref, op.reason) == XIAOTAI_ERR_BUSY) return true;
    live_lock_acquire();
    live_sess_voip_rejection_t *slot = &g_sess.reject_pending[i];
    if (same_rejection(slot, &op)) *slot = (live_sess_voip_rejection_t){0};
    live_lock_release();
    return false;
}

static void queue_rejection_locked(const live_sess_voip_rejection_t *op)
{
    unsigned free_slot = LIVE_REJECT_CAP;
    for (unsigned i = 0; i < LIVE_REJECT_CAP; ++i) {
        const live_sess_voip_rejection_t *slot = &g_sess.reject_pending[i];
        if (same_rejection(slot, op)) return;
        if (!slot->session && free_slot == LIVE_REJECT_CAP) free_slot = i;
    }
    if (free_slot == LIVE_REJECT_CAP) {
        XIAOTAI_LOGW(LIVE_TAG, "invitation rejection queue full");
        return;
    }
    g_sess.reject_pending[free_slot] = *op;
    g_sess.reject_deadline_us[free_slot] = xiaotai_time_us() + CALL_NOTICE_BUSY_US;
}

void live_call_reject_voip_owner(live_sess_voip_rejection_t op)
{
    if (!op.session || !op.reject) return;
    live_lock_acquire();
    queue_rejection_locked(&op);
    live_lock_release();
    (void)live_sess_flush_voip_rejections();
}

/* -------------------------------------------------------- call lifecycle */

const char *live_call_resolve_peer_name_locked(const char *peer_id)
{
    if (!peer_id || !peer_id[0]) return "";
    for (uint16_t i = 0U; i < live_snap_locked()->device_count; ++i) {
        if (strcmp(g_live.devices[i].id, peer_id) == 0 && g_live.devices[i].name[0])
            return g_live.devices[i].name;
    }
    return peer_id;
}

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
/* Caller holds live_lock. Moving an invitation keeps its generation, timer
 * and original absolute expiry. No queued invitation owns a media resource. */
static live_waiting_call_t live_call_take_waiting_locked(unsigned slot)
{
    live_waiting_call_t *q = g_sess.waiting;
    const live_waiting_call_t item = q[slot];
    --g_sess.waiting_count;
    memmove(q + slot, q + slot + 1, (g_sess.waiting_count - slot) * sizeof *q);
    q[g_sess.waiting_count] = (live_waiting_call_t){0};
    return item;
}

static void cancel_waiting_slot_locked(unsigned slot)
{
    xiaotai_timer_cancel(live_call_take_waiting_locked(slot).timer);
    live_publish_locked();
}

/* A repeated offer matches room and caller. A cancellation only names the room. */
bool live_waiting_device_locked(const xiaotai_cloud_service_call_signal *sig)
{
    for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
        const live_waiting_call_t *item = &g_sess.waiting[i];
        if (item->wechat || strcmp(item->room, sig->room_id)) continue;
        if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL) {
            cancel_waiting_slot_locked(i);
            return true;
        }
        if (!strcmp(item->peer, sig->caller_id)) return true;
    }
    return false;
}

bool live_waiting_voip_locked(const xiaotai_cloud_service_voip_signal *sig)
{
    for (unsigned i = 0; i < g_sess.waiting_count; ++i) {
        if (memcmp(&sig->ref, &g_sess.waiting[i].voip.ref, sizeof sig->ref)) continue;
        if (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED) cancel_waiting_slot_locked(i);
        return true;
    }
    return false;
}

void live_sess_cancel_waiting_locked(void)
{
    while (g_sess.waiting_count) xiaotai_timer_cancel(live_call_take_waiting_locked(0).timer);
}

void live_sess_drop_online_rings_locked(void)
{
    /* VoIP references belong to one login. Device invitations are keyed by room. */
    for (unsigned i = g_sess.waiting_count; i; --i)
        if (g_sess.waiting[i - 1].wechat)
            xiaotai_timer_cancel(live_call_take_waiting_locked(i - 1).timer);
}

bool live_call_wait_for_answer_locked(const xiaotai_cloud_service_call_signal *device,
                                      const live_sess_voip_rejection_t *wx,
                                      const char *name, bool video, live_call_video_t pair)
{
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING || g_sess.waiting_count == LIVE_WAITING_CALLS)
        return false;

    const uint64_t gen = live_alloc_gen_locked();
    const uint32_t ms = g_live.config.ring_timeout_ms;
    live_waiting_call_t item = {
        .call = {.state = XIAOTAI_UI_CALL_RINGING, .generation = gen, .incoming = 1, .ringing = 1,
                 .video = video, .video_dir = live_video_direction(pair)},
        .up = pair.up, .down = pair.down,
        .deadline = xiaotai_time_us() + (int64_t)ms * 1000,
        .wechat = wx != NULL,
    };
    if (xiaotai_timer_start(ms, live_call_on_ring_timeout, (void *)(uintptr_t)gen, &item.timer)) return false;
    if (wx) {
        item.voip = *wx;
        live_copy_utf8(item.call.peer, sizeof item.call.peer, name);
    } else {
        live_copy_utf8(item.room, sizeof item.room, device->room_id);
        live_copy_utf8(item.peer, sizeof item.peer, device->caller_id);
        live_copy_utf8(item.call.peer, sizeof item.call.peer, live_call_resolve_peer_name_locked(device->caller_id));
    }
    g_sess.waiting[g_sess.waiting_count++] = item;
    live_publish_locked();
    return true;
}

static void show_ring_locked(const live_waiting_call_t *item)
{
    /* Selecting swaps two rings. Promotion after a terminal event starts a new one. */
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING && !live_view_call_step_locked(CALL_RING)) return;
    live_view_set_call_locked(&item->call);
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    live_view_set_call_is_wechat_locked(item->wechat);
    g_live.call.ring_deadline_us = item->deadline;
    g_live.call.ring_timer_id = item->timer;
    g_live.call.online = item->wechat ? item->voip.ref.opaque[0] : 0U;
    g_live.call.voip_ref = item->voip.ref;
    g_sess.incoming = item->voip;
    memcpy(g_live.call_room, item->room, sizeof g_live.call_room);
    memcpy(g_live.call.peer_id, item->peer, sizeof g_live.call.peer_id);
    g_live.call.video_mode = item->up;
    g_live.call.down = item->down;
    g_live.call.orig_video_dir = item->call.video_dir;
    live_view_set_call_video_dir_locked(g_live.call.orig_video_dir);
    live_view_set_no_memory_locked(0U);
}

static void select_ring_locked(unsigned slot)
{
    live_waiting_call_t first = {
        .up = g_live.call.video_mode, .down = g_live.call.down,
        .call = live_snap_locked()->call, .deadline = g_live.call.ring_deadline_us,
        .timer = g_live.call.ring_timer_id, .voip = g_sess.incoming, .wechat = live_snap_locked()->call_is_wechat,
    };
    memcpy(first.room, g_live.call_room, sizeof first.room);
    memcpy(first.peer, g_live.call.peer_id, sizeof first.peer);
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
    const live_waiting_call_t item = live_call_take_waiting_locked(slot);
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
            live_call_reject_voip_owner(list->item[i].voip);
    }
    if (list->count) live_sess_start_call_notices();
}

bool live_call_expire_waiting_locked(uint64_t gen, live_sess_voip_rejection_t *out)
{
    const unsigned slot = live_waiting_index_locked(gen);
    if (slot == LIVE_WAITING_CALLS) return false;
    const live_waiting_call_t item = live_call_take_waiting_locked(slot);
    *out = item.wechat ? item.voip : (live_sess_voip_rejection_t){0};
    live_publish_locked();
    return true;
}

static bool reject_waiting_locked(uint64_t gen, waiting_rejections_t *out)
{
    const unsigned slot = live_waiting_index_locked(gen);
    if (slot == LIVE_WAITING_CALLS) return false;
    decline_locked(out, slot);
    live_publish_locked();
    return true;
}

static void decline_all_locked(waiting_rejections_t *out)
{
    while (g_sess.waiting_count) decline_locked(out, 0);
}

/* Only a busy waiting offer needs rejection. The caller validates the primary generation. */
static bool select_answer_locked(uint64_t gen)
{
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING ||
        gen == live_snap_locked()->call.generation) return true;
    const unsigned slot = live_waiting_index_locked(gen);
    if (slot == LIVE_WAITING_CALLS) return true;
    if (live_sess_system_busy_locked()) return false;
    select_ring_locked(slot);
    return true;
}

/* A promoted offline invitation needs a link-loss timer after unlocking. */
static bool promote_waiting_locked(waiting_rejections_t *out, xiaotai_ui_call_reason_t reason,
                                   bool offline_wechat)
{
    if (g_live.ai.io_stopping) {
        live_sess_cancel_waiting_locked();
    } else if (live_sess_system_busy_locked() ||
               (reason == XIAOTAI_UI_CLOUD_FAILED && !offline_wechat && !g_live.net_connected)) {
        decline_all_locked(out);
    } else if (g_sess.waiting_count) {
        const live_waiting_call_t next = live_call_take_waiting_locked(0);
        show_ring_locked(&next);
        return !g_live.net_connected;
    }
    return false;
}
#else
typedef uint8_t waiting_rejections_t;
static inline void send_declines_owner(const waiting_rejections_t *list) { (void)list; }
static inline void decline_all_locked(waiting_rejections_t *out) { (void)out; }
static inline bool select_answer_locked(uint64_t gen) { (void)gen; return true; }
static inline bool reject_waiting_locked(uint64_t gen, waiting_rejections_t *out)
{
    (void)gen;
    (void)out;
    return false;
}
static inline bool promote_waiting_locked(waiting_rejections_t *out, xiaotai_ui_call_reason_t reason,
                                          bool offline_wechat)
{
    (void)out;
    (void)reason;
    (void)offline_wechat;
    return false;
}
#endif

static void record_recent_call_locked(xiaotai_ui_call_reason_t reason)
{
    xiaotai_ui_recent_call_t entry = {0};
    entry.is_wechat = live_snap_locked()->call_is_wechat ? 1U : 0U;
    if (live_snap_locked()->call.incoming) {
        entry.direction = live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING ? (uint8_t)XIAOTAI_UI_CALL_DIR_INCOMING
                                             : (uint8_t)XIAOTAI_UI_CALL_DIR_MISSED;
    } else {
        entry.direction = (uint8_t)XIAOTAI_UI_CALL_DIR_OUTGOING;
    }
    entry.video = live_snap_locked()->call.video;
    entry.end_reason = (uint8_t)reason;
    entry.contact_index_valid = g_live.call.contact_index_valid ? 1U : 0U;
    entry.contact_index = g_live.call.contact_index_valid ? g_live.call.contact_index : 0U;
    if (live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING && g_live.call.talk_start_us > 0) {
        const int64_t elapsed_us = xiaotai_time_us() - g_live.call.talk_start_us;
        if (elapsed_us > 0) {
            const uint64_t secs = (uint64_t)elapsed_us / 1000000ULL;
            entry.duration_s = secs > UINT32_MAX ? UINT32_MAX : (uint32_t)secs;
        }
    }
    if (live_view_locked()->wall_clock_synced && live_view_locked()->wall_clock_anchor_unix_s > 0) {
        const int64_t delta_us = xiaotai_time_us() - live_view_locked()->wall_clock_anchor_mono_us;
        const int64_t unix_s = live_view_locked()->wall_clock_anchor_unix_s + (delta_us > 0 ? (delta_us / 1000000LL) : 0LL);
        if (unix_s > 0) {
            entry.timestamp_s = unix_s > UINT32_MAX ? UINT32_MAX : (uint32_t)unix_s;
        }
    }
    live_copy_utf8(entry.peer, sizeof entry.peer, live_snap_locked()->call.peer);

    live_view_record_locked(&entry);
}

void live_sess_finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources)
{
    bool active_match = false;
    bool cancel = false;
    bool check_sys = false;
    bool keep_lease = false;
    live_sess_voip_rejection_t decline = {0};
    uint64_t rtc_gen = 0U;
    waiting_rejections_t others = {0};
    bool offline_ring = false;
    live_lock_acquire();
    if (live_snap_locked()->call.generation == gen && live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        const bool offline_wechat = live_snap_locked()->call_is_wechat && !g_live.net_connected &&
                                    live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING;
        active_match = true;
        record_recent_call_locked(reason);
        /* Readers count a running call themselves, a finished one keeps the length just recorded. */
        live_view_set_call_talking_s_locked(live_view_locked()->recent_calls[0].duration_s);
        if (live_snap_locked()->call_is_wechat) {
            const bool local = reason != XIAOTAI_UI_PEER_CANCEL && reason != XIAOTAI_UI_PEER_REJECT &&
                               reason != XIAOTAI_UI_PEER_HANGUP;
            cancel = local && g_sess.outgoing.attempt == gen;
            if (local && live_snap_locked()->call.incoming) decline = g_sess.incoming;
        }
        g_sess.incoming = (live_sess_voip_rejection_t){0};
        if (cancel) g_sess.cancel_pending = g_sess.outgoing;
        g_sess.outgoing = (live_sess_voip_attempt_t){0};
        g_live.call.online = 0;
        memset(g_live.call.dial_ends, 0, sizeof g_live.call.dial_ends);
        g_live.call.next_dial_end = 0U;
        g_live.call.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.call.down = 0;
        g_live.call.orig_video_dir = XIAOTAI_UI_CALL_VIDEO_NONE;
        g_live.call.contact_index_valid = false;
        g_live.call.contact_index = 0U;
        ++g_sess.view_depth;
        /* An access request reserves a generation before opening any RTC. */
        const bool awaiting_access = live_snap_locked()->call.incoming &&
                                     live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING &&
                                     g_live.call.access == CALL_ACCESS_NONE;
        rtc_gen = awaiting_access ? 0U : g_live.call.rtc_gen;
        g_live.call.info_ready_rtc = 0U;
        g_live.call.rtc_gen = 0U;
        live_sess_cancel_call_timers_locked();
        live_view_call_step_locked(CALL_END);
        live_view_set_call_ringing_locked(0U);
        live_view_set_call_previous_released_locked(0U);
        live_view_set_call_cloud_connected_locked(0U);
        live_view_set_call_media_ready_locked(0U);
        live_view_set_call_end_reason_locked((uint8_t)reason);
        live_view_set_call_mic_muted_locked(0U);
        live_view_set_call_camera_off_locked(0U);
        live_view_set_call_video_rotation_locked(0U);
        live_view_set_call_video_dir_locked(XIAOTAI_UI_CALL_VIDEO_NONE);
        live_view_set_call_is_wechat_locked(0U);
        g_live.call.access = CALL_ACCESS_NONE;
        g_live.call.handover_gen = 0U;
        g_live.call.handover_drain_err = XIAOTAI_OK;
        g_live.call.lease_retry = false;
        g_live.call.access_retry_gen = 0U;
        g_live.call.talk_start_us = 0;
        /* A ringing invitation borrows the call view, never the pending dial's lease. */
        keep_lease = g_live.call.pending_dial.active ||
                     (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen != 0U &&
                      g_live.draining_rtc_gen == g_live.call.lease_draining_rtc_gen &&
                      !g_live.ai.io_stopping);
        offline_ring = promote_waiting_locked(&others, reason, offline_wechat);
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
        live_publish_locked();
    }
    live_lock_release();
    if (active_match) {
        live_ring_stop_owner();
        live_ring_start_owner(); /* A queued invitation may have been promoted. */
        live_sess_notify_progress();
    }

    send_declines_owner(&others);
    if (offline_ring) live_session_on_link_lost();
    if (cancel && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY) live_sess_arm_drain_retry_owner();
    if (decline.session) live_call_reject_voip_owner(decline);
    if (active_match && teardown_resources) {
        if (rtc_gen != 0U) {
            (void)live_sess_stop_pump_if_running(rtc_gen);
            (void)live_sess_stop_media_for_gen(rtc_gen);
            if (live_sess_stop_cloud_rtc(rtc_gen) == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                g_live.draining_rtc_gen = rtc_gen;
                if (g_live.call.lease.active && !g_live.ai.io_stopping) {
                    g_live.call.lease_draining_rtc_gen = rtc_gen;
                    keep_lease = true;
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
    if (active_match && !keep_lease) {
        live_sess_lease_release_owner(&g_live.call.lease);
    }
    if (active_match) {
        live_lock_acquire();
        check_sys = !g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE;
        live_sess_leave_view_locked();
        live_lock_release();
        if (check_sys) live_sess_try_complete_pending_system_action_owner();
        /* A call that only rang held no lease, so nothing else brings the listener back. */
        live_sess_schedule_passive_view_reconcile();
    }
}

void live_call_on_ring_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    live_sess_voip_rejection_t rejection = {0};
    if (live_call_expire_waiting_locked(gen, &rejection)) {
        live_lock_release();
        live_call_reject_voip_owner(rejection);
        return;
    }
    if (live_snap_locked()->call.generation == gen && live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING) {
        g_live.call.ring_timer_id = 0U;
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
    const bool lost = live_snap_locked()->call.generation == gen && live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING &&
                      g_live.call.link_deadline_us != 0;
    g_live.call.link_timer_id = 0U;
    g_live.call.link_deadline_us = 0;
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
    const uint64_t gen = live_snap_locked()->call.generation;
    bool end = !g_live.net_connected && live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING;
    if (end) live_sess_drop_online_rings_locked();
    if (end && live_snap_locked()->call_is_wechat) {
        /* No request can reach the platform now, and this one is void after the next login. */
        g_sess.incoming = (live_sess_voip_rejection_t){0};
    } else if (end) {
        if (g_live.call.link_deadline_us == 0) {
            xiaotai_timer_cancel(g_live.call.link_timer_id);
            g_live.call.link_timer_id = 0U;
            g_live.call.link_deadline_us = xiaotai_time_us() + (int64_t)RING_LINK_GRACE_MS * 1000;
            end = xiaotai_timer_start(RING_LINK_GRACE_MS, on_link_grace, (void *)(uintptr_t)gen,
                                      &g_live.call.link_timer_id) != XIAOTAI_OK;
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

void live_sess_start_answer_owner(uint64_t gen)
{
    uint32_t answer_ms = 0U;
    bool ring_expired = false;
    bool sys_busy = false;

    live_lock_acquire();
    if (!select_answer_locked(gen)) {
        live_lock_release();
        live_sess_call_reject_action_owner(gen);
        return;
    }
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING || live_snap_locked()->call.generation != gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    sys_busy = live_sess_system_busy_locked();
    uint8_t up, down;
    live_call_profile(g_live.caps, &up, &down);
    const bool unavailable = live_snap_locked()->call.video &&
        (!live_snap_locked()->call.video_dir || (g_live.call.video_mode && g_live.call.video_mode != up) ||
         (g_live.call.down && g_live.call.down != down));
    if (!sys_busy) {
        if (live_sess_deadline_expired(g_live.call.ring_deadline_us)) {
            ring_expired = true;
        } else {
            answer_ms = g_live.config.answer_timeout_ms;
        }
    }
    live_lock_release();

    if (sys_busy || unavailable) {
        live_sess_call_reject_action_owner(gen);
        return;
    }
    if (ring_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
        return;
    }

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
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_RINGING || live_snap_locked()->call.generation != gen ||
        live_sess_system_busy_locked()) {
        live_lock_release();
        xiaotai_timer_cancel(tid);
        live_diag_count_stale();
        return;
    }
    if (g_live.call.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.call.ring_timer_id);
        g_live.call.ring_timer_id = 0U;
    }
    g_live.call.ring_deadline_us = 0;
    g_live.call.answer_timer_id = tid;
    g_live.call.answer_deadline_us = ans_deadline;
    live_view_set_call_mic_muted_locked(0U);
    live_view_set_call_camera_off_locked(0U);
    live_view_set_call_video_rotation_locked(0U);
    live_view_call_step_locked(CALL_ACCEPT);
    live_view_set_no_memory_locked(0U);
    /* ringing stays set through incoming setup until TALKING or terminal exit. */
    live_view_set_call_previous_released_locked(0U);
    live_view_set_call_cloud_connected_locked(0U);
    live_view_set_call_media_ready_locked(0U);
    g_live.call.handover_gen = gen;
    g_live.call.handover_drain_err = XIAOTAI_OK;
    /* Answer preemption immediately cancels and wipes any pending AI handoff
     * (including room password) so old handoffs never swallow answer handover. */
    const bool ai_was_ending = live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING;
    const uint64_t ai_ending_gen = live_snap_locked()->ai.generation;
    live_sess_clear_ai_handoff_locked();
    if (ai_was_ending) g_live.ai.handoff_cancel_biz_gen = ai_ending_gen;
    waiting_rejections_t others = {0};
    decline_all_locked(&others);
    live_publish_locked();
    live_lock_release();

    live_ring_stop_owner();
    /* Cancel any lower-priority pending waiter before requesting call lease. */
    send_declines_owner(&others);
    live_sess_cancel_pending_fg_owner(false);
    live_sess_cancel_pending_dial_owner(false);
    live_diag_count_handover_req();
    live_call_request_answer_lease_owner(gen);
}

void live_sess_call_reject_action_owner(uint64_t generation)
{
    char room[64] = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool match = false;
    live_lock_acquire();
    waiting_rejections_t rejected = {0};
    if (reject_waiting_locked(generation, &rejected)) {
        live_lock_release();
        send_declines_owner(&rejected);
        return;
    }
    if (live_snap_locked()->call.state == XIAOTAI_UI_CALL_RINGING && live_snap_locked()->call.generation == generation) {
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
