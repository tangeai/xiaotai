// SPDX-License-Identifier: MIT
/* Private to call_ring.c. Headless calls have only the primary invitation. */
#ifdef LIVE_WAITING_CALLS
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
        .wechat = wx != NULL, .online = g_live.online_gen,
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
    cancel_auto_locked();
    g_live.call.online = item->online;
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
        .timer = g_live.call.ring_timer_id, .online = g_live.call.online,
        .voip = g_sess.incoming, .wechat = live_snap_locked()->call_is_wechat,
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
