// SPDX-License-Identifier: MIT
/* Outgoing calls and in-call actions. */
#include "live_policy.h"
#include "call_internal.h"
#include "live_local_runtime.h"

#include <string.h>
#include "xiaotai/port/log.h"

/* The contact book may change while a dial waits for the previous lease. */
void live_sess_remember_dial_locked(uint64_t gen, const char *peer, bool video)
{
    live_call_domain_t *call = &g_live.call;
    call->dial_target.generation = gen;
    call->dial_target.video = video;
    live_copy_utf8(call->dial_target.peer, sizeof call->dial_target.peer, peer);
}

void live_sess_publish_dial_failure(uint64_t gen)
{
    live_lock_acquire();
    if (live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    live_view_dial_failed_locked(gen);
    if (gen && gen == g_live.call.dial_target.generation) {
        live_view_set_peer_locked(g_live.call.dial_target.peer);
        live_view_set_call_video_locked(g_live.call.dial_target.video);
    }
    live_publish_locked();
    live_lock_release();
}

#if CORE_ANY_CALL
static void request_guide_owner(uint64_t book)
{
    if (live_guide_cancel_owner() == GUIDE_PENDING) return;
#if LIVE_LOCAL_WORKERS
    if (live_sound_playback_owner()) return;
#endif
    live_lock_acquire();
    const xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    const bool ready = hooks.on_local_guide && s->binding.state == XIAOTAI_UI_BOUND && s->online &&
        s->contacts_generation == book && !g_live.contacts_refresh && !g_live.ai.io_stopping &&
        !live_sess_session_open_locked() && !live_sess_system_busy_locked() && !live_watch_owned_locked() &&
        !g_live.draining_rtc_gen && !g_live.media_gen && !g_live.call.lease.active &&
        g_live.ai.target == AI_EMPTY &&
        g_live_variant.account != ACCOUNT_REVOKED && g_live.contact_identity.book == LIVE_BOOK_COMPLETE;
    live_lock_release();
    if (!ready) return;
    const uint64_t id = live_next_prompt_generation();
    const xiaotai_err_t rc = hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION, id, hooks.ctx);
    if (rc != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "local guide not admitted (%d)", (int)rc);
        return;
    }
    live_lock_acquire();
    const bool stale = g_live.ai.io_stopping || !live_snap_locked()->online || g_live.contacts_refresh ||
        g_live.contact_identity.book != LIVE_BOOK_COMPLETE ||
        live_snap_locked()->contacts_generation != book || live_snap_locked()->binding.state != XIAOTAI_UI_BOUND;
    if (!stale) g_live.guide_request = id;
    live_lock_release();
    if (stale) (void)hooks.on_local_guide(XIAOTAI_LIVE_GUIDE_CANCEL, id, hooks.ctx);
}

static bool guide_if_empty_locked(uint8_t action, bool busy)
{
    /* A pending refresh can leave a previously empty snapshot visible.
     * Neither that snapshot nor an incomplete result proves absence. */
    if (action == XIAOTAI_UI_WECHAT_AUDIO_DIAL && !g_live.caps.screen_width &&
        (busy || !live_snap_locked()->online || g_live.contacts_refresh ||
         g_live.contact_identity.book != LIVE_BOOK_COMPLETE)) return false;
    g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                            : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
    live_publish_locked();
    return action == XIAOTAI_UI_WECHAT_AUDIO_DIAL && !g_live.caps.screen_width &&
           g_live_variant.system_hooks.on_local_guide != NULL;
}

/* Both UI and voice dials reserve the same completion slot before publishing DIALING. */
void live_sess_queue_dial_owner(live_ai_io_op_t *op, uint32_t timeout)
{
    const uint64_t gen = op->biz_gen;
    uint32_t tid;
    xiaotai_err_t err = xiaotai_timer_start(timeout, live_sess_on_answer_timeout, (void *)(uintptr_t)gen, &tid);
    if (!err) {
        live_lock_acquire();
        const bool current = !g_live.ai.io_stopping && live_snap_locked()->call.generation == gen &&
                             live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING;
        if (current) g_live.call.answer_timer_id = tid;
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
        if (g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    } else {
        live_ring_start_owner();
        live_sess_arm_drain_retry_owner();
    }
}
#endif

void live_sess_continue_dial_with_lease_owner(uint64_t gen, uint64_t book_gen, uint16_t index, uint8_t action)
{
#if CORE_ANY_CALL
    const bool wechat = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
    if (cancel_busy) live_sess_arm_drain_retry_owner();
    bool video = action != XIAOTAI_UI_WECHAT_AUDIO_DIAL && action != XIAOTAI_UI_DIAL;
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
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->ai.state || live_snap_locked()->room.state || live_snap_locked()->view.state || view_is_standby(g_live.view.role) ||
        g_live.view.close != VIEW_OPEN ||
        live_snap_locked()->contacts_generation == 0U || book_gen != live_snap_locked()->contacts_generation ||
        (!wechat && index >= live_snap_locked()->device_count) || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        /* The dial waited for the old link and the contacts went away meanwhile. */
        const bool lost_contacts = !g_live.ai.io_stopping && !live_sess_system_busy_locked() &&
                                   live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                                   book_gen != live_snap_locked()->contacts_generation;
        live_lock_release();
        live_sess_lease_release_owner(&g_live.call.lease);
        if (lost_contacts) live_sess_publish_dial_failure(gen);
        return;
    }
    if (wechat) {
        const bool any_wechat = live_snap_locked()->wechat_count > 0U || g_live.has_wechat || g_live.wechat_entry_count > 0U;
        if (!any_wechat && index == 0U) {
            guide_if_empty_locked(action, cancel_busy);
            live_lock_release();
            live_sess_lease_release_owner(&g_live.call.lease);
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
            live_sess_lease_release_owner(&g_live.call.lease);
            live_sess_publish_dial_failure(gen);
            return;
        }
    } else {
        memcpy(peer_id, g_live.devices[index].id, sizeof peer_id);
        memcpy(peer_name, g_live.devices[index].name, sizeof peer_name);
    }
    const uint64_t online = g_live.online_gen;
    const live_call_video_t pair = live_dial_video_locked(action, index);
    if (!live_video_direction(pair) && live_audio_fallback() && (wechat || XIAOTAI_FEATURE_CALL)) video = false;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    if (cancel_busy || (video && !live_video_direction(pair)) ||
        (pair.up && !(g_live.call.lease.mask & XIAOTAI_RESOURCE_CAMERA)) ||
        (pair.down && !(g_live.call.lease.mask & XIAOTAI_RESOURCE_SCREEN))) {
        live_lock_release();
        xiaotai_live_wipe(&contact, sizeof contact);
        live_sess_lease_release_owner(&g_live.call.lease);
        live_sess_publish_dial_failure(gen);
        return;
    }

    if (!has_cloud || !cops.rtc_start || g_live.ai.io_stopping ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
        g_live.ai.target != AI_EMPTY ||
        (wechat && (!online || !cops.voip_cancel ||
                    !(use_opaque_ref ? cops.voip_call_by_ref != NULL : use_legacy_contact && cops.voip_call)))) {
        live_lock_release();
        xiaotai_live_wipe(&contact, sizeof contact);
        live_sess_lease_release_owner(&g_live.call.lease);
        live_sess_publish_dial_failure(gen);
        return;
    }
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    g_live.call.voip_ref = (xiaotai_cloud_service_voip_ref){0};
    g_live.call.online = online;
    g_live.call.contact_index = index;
    g_live.call.contact_index_valid = book_gen == live_snap_locked()->contacts_generation;
    g_live.call.rtc_gen = 0U;
    live_view_set_no_memory_locked(0U);
    live_view_dial_locked(gen, video, wechat);
    live_agree_video_locked(pair);
    live_view_set_peer_locked(peer_name[0] ? peer_name : peer_id);
    /* Keep the stable ID private even when the display name is empty. */
    memcpy(g_live.call.peer_id, wechat && index < g_live.wechat_entry_count ? g_live.wechats[index].id : peer_id,
           sizeof g_live.call.peer_id);
    g_live.call_room[0] = '\0';
    g_live.ai.target = AI_INFLIGHT;
    uint32_t timeout = g_live.config.ring_timeout_ms;
    g_live.call.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    live_publish_locked();
    live_lock_release();

    live_ai_io_op_t op = {
        .kind = LIVE_CALL_DIAL, .biz_gen = gen, .online_gen = online, .cs = cs, .cops = cops,
        .wechat = wechat, .video = video,
        .dir = live_voip_direction(pair),
    };
    op.handoff.has_opaque_ref = use_opaque_ref;
    op.handoff.opaque_ref = opaque_ref;
    op.handoff.wechat_contact = contact;
    memcpy(op.handoff.peer_id, peer_id, sizeof peer_id);
    xiaotai_live_wipe(&contact, sizeof contact);
    live_sess_queue_dial_owner(&op, timeout);
#else
    (void)gen;
    (void)book_gen;
    (void)index;
    (void)action;
#endif
}

void live_sess_start_dial_owner(uint64_t book_gen, uint16_t index, uint8_t action)
{
#if CORE_ANY_CALL
    if (live_action_disabled(action)) return;
    const bool wechat = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
    if (cancel_busy) live_sess_arm_drain_retry_owner();
    const bool video = action != XIAOTAI_UI_WECHAT_AUDIO_DIAL && action != XIAOTAI_UI_DIAL;

    live_lock_acquire();
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() ||
        live_snap_locked()->ai.state || live_snap_locked()->room.state ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
        live_snap_locked()->contacts_generation == 0U || book_gen != live_snap_locked()->contacts_generation ||
        (!wechat && index >= live_snap_locked()->device_count) || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    if (wechat) {
        const bool any_wechat = live_snap_locked()->wechat_count > 0U || g_live.has_wechat || g_live.wechat_entry_count > 0U;
        if (!any_wechat && index == 0U) {
            const bool guide = guide_if_empty_locked(action, cancel_busy);
            live_lock_release();
            if (guide) request_guide_owner(book_gen);
            return;
        }
        const bool valid_idx = (index < g_live.wechat_entry_count) || (index == 0U && g_live.has_wechat);
        if (!valid_idx) {
            live_lock_release();
            return;
        }
    }
    const bool call_lease_busy = g_live.call.lease.active;
    const live_call_video_t pair = live_dial_video_locked(action, index);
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
    const bool fallback = video && !live_video_direction(pair) && live_audio_fallback() &&
                          (wechat || XIAOTAI_FEATURE_CALL);
    if (fallback) action = wechat ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_DIAL;
    live_sess_remember_dial_locked(gen, peer, video && !fallback);
    live_lock_release();

    if (cancel_busy || call_lease_busy || (video && !fallback && !live_video_direction(pair))) {
        live_sess_publish_dial_failure(gen);
        return;
    }

    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                          (pair.up ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                          (pair.down ? XIAOTAI_RESOURCE_SCREEN : 0U);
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
    g_live.call.lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = granted};
    g_live.call.lease_draining_rtc_gen = 0U;
    if (!granted) {
        g_live.call.pending_dial = (live_pending_dial_t){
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
#else
    (void)book_gen;
    (void)index;
    (void)action;
#endif
}

void live_sess_call_hangup_action_owner(uint64_t generation)
{
    char room[64] = {0};
    bool match = false;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *) = NULL;
    live_lock_acquire();
    const uint8_t state = live_snap_locked()->call.state;
    if (live_snap_locked()->call.generation == generation &&
        state != XIAOTAI_UI_CALL_IDLE && state != XIAOTAI_UI_CALL_RINGING) {
        match = true;
        memcpy(room, g_live.call_room, sizeof room);
        cs = g_live.cloud_session;
        if (state == XIAOTAI_UI_CALL_DIALING) {
            tell = g_live.cloud_ops.call_cancel;
        } else if (!live_snap_locked()->call_is_wechat && live_snap_locked()->call.incoming &&
                   state == XIAOTAI_UI_CALL_ANSWERING && g_live.call.access == CALL_ACCESS_NONE) {
            /* CONNECTING precedes call_info dispatch. From then on hangup must
             * share its business slot, even before access or RTC readiness. */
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

#if CORE_ANY_CALL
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
    if (live_snap_locked()->call.generation == generation &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING) {
        match = true;
        next_muted = live_snap_locked()->call_mic_muted == 0U;
        rtc_gen = g_live.call.rtc_gen;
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
            /* A failed close leaves transport held. Retire the generation
             * instead of advertising a live microphone that cannot resume. */
            if (next_muted) live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, true);
            return;
        }
    }
    live_lock_acquire();
    if (live_snap_locked()->call.generation == generation &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING) {
        live_view_set_call_mic_muted_locked(next_muted ? 1U : 0U);
        live_publish_locked();
    }
    live_lock_release();
#endif
}
#endif

#if XIAOTAI_FEATURE_VIDEO_CALL
void live_sess_call_camera_toggle_action_owner(uint64_t generation)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    live_sess_toggle_inputs_owner(generation, true);
#else
    live_lock_acquire();
    if (live_snap_locked()->call.generation != generation ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_TALKING ||
        g_live.call.video_mode == XIAOTAI_VIDEO_OFF) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    const bool next_off = live_snap_locked()->call_camera_off == 0U;
    const uint64_t rtc = g_live.call.rtc_gen;
    const xiaotai_live_media_ops_t media = *live_media_ops();
    live_lock_release();
    if (!rtc || !media.set_inputs) return;
    /* Microphone publication is independently gated by set_capture on this path. */
    const xiaotai_media_status_t status = media.set_inputs(
        rtc, false, next_off ? XIAOTAI_MEDIA_CAMERA_OFF : XIAOTAI_MEDIA_CAMERA_LIVE);
    live_lock_acquire();
    if (g_live.ai.io_stopping || g_live.call.rtc_gen != rtc ||
        live_snap_locked()->call.generation != generation ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_TALKING) {
        live_lock_release();
        return;
    }
    if (status != XIAOTAI_MEDIA_OK) {
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "camera toggle failed: status=%d", (int)status);
        if (status == XIAOTAI_MEDIA_IO || status == XIAOTAI_MEDIA_BUSY)
            live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, true);
        return;
    }
    live_view_set_call_camera_off_locked(next_off ? 1U : 0U);
    if (next_off) {
        live_view_set_call_video_dir_locked(
            (g_live.call.orig_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV)
                ? XIAOTAI_UI_CALL_VIDEO_RECVONLY
                : XIAOTAI_UI_CALL_VIDEO_NONE);
    } else {
        live_view_set_call_video_dir_locked(g_live.call.orig_video_dir);
    }
    live_publish_locked();
    live_lock_release();
#endif
}

void live_sess_call_video_rotate_action_owner(uint64_t generation)
{
    live_lock_acquire();
    if (live_snap_locked()->call.generation != generation ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_TALKING ||
        (live_snap_locked()->call.video == 0U && g_live.call.down == 0U)) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    live_view_set_call_video_rotation_locked((uint8_t)((live_snap_locked()->call_video_rotation + 1U) & 3U));
    live_publish_locked();
    live_lock_release();
}
#endif
