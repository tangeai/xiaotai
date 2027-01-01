// SPDX-License-Identifier: MIT
#include "live_policy.h"
#include "live_session_internal.h"
#include "call_video.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/cloud_ai_wire.h"
#include "live_local_runtime.h"
#include "xiaotai/port/log.h"

#if XIAOTAI_FEATURE_AI_TALK
static void send_ai_tool_reply_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *msg,
                                     int32_t error_code, const char *status, const char *message,
                                     const xiaotai_cloud_ai_sound *sound)
{
    if (!msg || !msg->u.method.reply_required) return;
    live_ai_io_op_t op = {.kind = LIVE_AI_IO_SEND_CMD, .biz_gen = biz_gen, .rtc_gen = rtc_gen};
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.rtc_send_command &&
        live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE &&
        live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        op.cs = g_live.cloud_session;
        op.cops = g_live.cloud_ops;
    }
    live_lock_release();
    if (!op.cs) return;

    const ai_tx_t tx = {.item = &op, .packet = &op.packet};
    ai_tool_reply(&tx, msg, error_code, status, message, sound);
}

static void send_ai_tool_error_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *msg,
                                     int32_t error_code, const char *status, const char *message)
{
    send_ai_tool_reply_owner(biz_gen, rtc_gen, msg, error_code, status, message, NULL);
}

#if CORE_ANY_CALL
static ai_peer_t peer_locked(bool wechat, uint16_t index, bool first_matches)
{
    if (wechat) {
        const live_wechat_entry_t *w = &g_live.wechats[index];
        return (ai_peer_t){.id = w->id, .name = w->display_name, .alias_match = first_matches && w->legacy_first};
    }
    const live_device_entry_t *d = &g_live.devices[index];
    return (ai_peer_t){.id = d->id, .name = d->name, .offline = d->online_known && !d->online};
}

static bool omitted_locked(bool wechat, const char *name)
{
    return live_name_left_out(wechat ? &g_live.left_out_wechats : &g_live.left_out_devices, name);
}

static xiaotai_cloud_service_peer_match match_first_locked(const char *id)
{
    return g_live.cloud_ops.match_peer ? g_live.cloud_ops.match_peer(&g_live.first_wechat, id)
                                      : (xiaotai_cloud_service_peer_match){0};
}

static uint8_t direction_locked(bool wechat, uint16_t index)
{
    return live_video_direction(live_dial_video_locked(wechat ? XIAOTAI_UI_WECHAT_VIDEO_DIAL : XIAOTAI_UI_VIDEO_DIAL,
                                                        index));
}

static void resolve_route_locked(uint16_t matched_idx, bool routable, live_ai_handoff_t *handoff, ai_tool_reply_t *reply)
{
    const live_wechat_entry_t *w = &g_live.wechats[matched_idx];
    const bool can_opaque = w->has_opaque_ref && g_live.cloud_ops.voip_call_by_ref != NULL;
    const bool can_legacy = w->legacy_first && routable && g_live.cloud_ops.voip_call;
    if (!g_live.cloud_ops.voip_cancel || (!g_live.cloud_ops.voip_call && !g_live.cloud_ops.voip_call_by_ref)) {
        reply->err_status = "unsupported";
        reply->err_message = "当前不支持微信通话";
    } else if (!can_opaque && !can_legacy) {
        reply->err_status = "route_unavailable";
        reply->err_message = "该微信联系人缺少完整呼叫路由信息";
    } else {
        handoff->has_opaque_ref = can_opaque;
        if (can_opaque) handoff->opaque_ref = w->opaque_ref;
        else handoff->wechat_contact = g_live.first_wechat;
    }
}
#endif

static bool ai_tool_ready_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    return !g_live.ai.io_stopping && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
           live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == rtc_gen &&
           ai_handshake_complete(g_live.ai.phase);
}

static bool apply_ai_sound_owner(uint64_t biz_gen, uint64_t rtc_gen, xiaotai_cloud_ai_sound *sound)
{
    live_lock_acquire();
    const bool ready = ai_tool_ready_locked(biz_gen, rtc_gen) && g_live.ai.transfer == AI_FREE &&
                       !live_sess_system_busy_locked();
    const xiaotai_live_media_ops_t media = *live_media_ops();
    const xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    live_lock_release();

    if (!ready || !ai_set_output(&media, sound)) return false;
    const unsigned volume = sound->volume;
    const bool muted = sound->muted;
    live_lock_acquire();
    live_view_output_locked(XIAOTAI_MEDIA_OK, volume, muted);
    live_publish_locked();
    live_lock_release();
    if (!hooks.on_setting_changed) return true;
    const xiaotai_err_t level = hooks.on_setting_changed(XIAOTAI_UI_SETTING_VOLUME, volume, hooks.ctx);
    const xiaotai_err_t speaker = hooks.on_setting_changed(XIAOTAI_UI_SETTING_SPEAKER_ENABLED, !muted, hooks.ctx);
    return !level && !speaker;
}

/* Consumes the locked decision and releases live_lock. UI dials use the
 * same no-reply path as a voice notification, including rollback on enqueue failure. */
static void schedule_handoff_locked(live_ai_handoff_t *handoff, const xiaotai_cloud_ai_message *request,
                                    const ai_tool_reply_t *reply)
{
    const uint64_t biz_gen = handoff->biz_gen, rtc_gen = handoff->rtc_gen;
    const live_ai_handoff_kind_t kind = handoff->kind;
    live_ai_io_op_t op = {
        .kind = LIVE_AI_IO_TOOL_HANDOFF,
        .biz_gen = biz_gen,
        .rtc_gen = rtc_gen,
        .cs = g_live.cloud_session,
        .cops = g_live.cloud_ops,
    };

    if (!ai_handoff_reply(request, reply, &op.packet)) {
        live_lock_release();
        xiaotai_live_wipe(handoff, sizeof *handoff);
        return;
    }

    g_live.ai.handoff = *handoff;
    g_live.ai.transfer = AI_REPLY;
    g_live.ai.reply = AI_EMPTY;
    g_live.ai.handoff_reply_failed = false;
    g_live.ai.handoff_remote_ended = false;
    live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ENDING);
    live_publish_locked();
    live_lock_release();

    const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
    xiaotai_live_wipe(&op, sizeof op);
    xiaotai_live_wipe(handoff, sizeof *handoff);
    if (qerr != XIAOTAI_OK) {
        bool restored = false;
        live_lock_acquire();
        if (g_live.ai.transfer == AI_REPLY && live_snap_locked()->ai.generation == biz_gen &&
            g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING) {
            live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
            live_sess_clear_ai_handoff_locked();
            live_publish_locked();
            restored = true;
        }
        live_lock_release();
        if (restored) (void)live_opening_owner(rtc_gen, OPEN_CHECK);
    }
    ai_handoff_scheduled(biz_gen, rtc_gen, kind, qerr);
}

#if CORE_ANY_CALL
uint64_t live_sess_ai_dial_actions_locked(void)
{
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    if (g_live.ai.io_stopping || s->ai.state != XIAOTAI_UI_SESSION_ACTIVE || !g_live.fg_rtc_gen ||
        !ai_can_handoff(g_live.ai.phase, s->call.state != XIAOTAI_UI_CALL_IDLE) ||
        g_live.ai.transfer != AI_FREE || g_live.ai.target != AI_EMPTY || g_live.ai.failure != AI_FAIL_NONE ||
        live_sess_system_busy_locked() || s->provisioning != XIAOTAI_UI_SETUP_OFF ||
        s->room.state || s->view.state ||
        view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active || g_live.call.lease.active ||
        g_live.call.handover_gen || !s->contacts_generation || !s->online || !g_live.cloud_online ||
        !g_live.online_gen || !g_live.has_cloud_ops || !g_live.cloud_session || !g_live.cloud_ops.rtc_start ||
        g_live_variant.account == ACCOUNT_REVOKED)
        return 0;
#ifdef LIVE_WAITING_CALLS
    if (g_sess.waiting_count) return 0;
#endif
    uint64_t mask = 0;
    if (s->device_count && g_live.cloud_ops.call_request)
        mask |= UINT64_C(1) << XIAOTAI_UI_DIAL;
    if (s->wechat_count && g_live.wechat_entry_count && g_live.cloud_ops.voip_cancel &&
        (g_live.cloud_ops.voip_call_by_ref || g_live.cloud_ops.voip_call))
        mask |= UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL;
    return mask;
}

xiaotai_err_t live_sess_ai_dial_target_locked(const xiaotai_ui_request_t *req)
{
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    if ((req->action != XIAOTAI_UI_DIAL && req->action != XIAOTAI_UI_WECHAT_AUDIO_DIAL) ||
        live_action_disabled(req->action) || req->generation != s->contacts_generation ||
        !(live_sess_ai_dial_actions_locked() & (UINT64_C(1) << req->action)))
        return XIAOTAI_ERR_INVALID_STATE;
    if (live_sess_call_end_pending_locked()) return XIAOTAI_ERR_BUSY;
    const uint16_t index = req->value;
    if (req->action == XIAOTAI_UI_DIAL) {
        if (index >= s->device_count) return XIAOTAI_ERR_NOT_FOUND;
        const live_device_entry_t *d = &g_live.devices[index];
        if (!d->id[0] || (d->online_known && !d->online)) return XIAOTAI_ERR_INVALID_STATE;
    } else {
        if (index >= s->wechat_count || index >= g_live.wechat_entry_count) return XIAOTAI_ERR_NOT_FOUND;
        if (g_sess.cancel_pending.attempt) return XIAOTAI_ERR_BUSY;
        const live_wechat_entry_t *w = &g_live.wechats[index];
        const xiaotai_live_cloud_ops_t *ops = &g_live.cloud_ops;
        if (w->has_opaque_ref) {
            if (!ops->voip_call_by_ref) return XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (index || !w->legacy_first || !g_live.has_wechat || !ops->voip_call || !ops->match_peer ||
                   !ops->match_peer(&g_live.first_wechat, w->id).routable) {
            return XIAOTAI_ERR_NOT_FOUND;
        }
    }
    return XIAOTAI_OK;
}

void live_sess_ai_dial_owner(const xiaotai_ui_request_t *req, uint64_t ai_gen)
{
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    g_live.queued_dial.ai_gen = 0;
    /* Never dispatch a stale handoff as an ordinary dial. Validate and copy
     * the route in the same critical section that commits ACTIVE -> ENDING. */
    if (ai_gen != live_snap_locked()->ai.generation || live_sess_ai_dial_target_locked(req)) {
        live_lock_release();
    } else {
        const bool wechat = req->action == XIAOTAI_UI_WECHAT_AUDIO_DIAL;
        live_ai_handoff_t handoff = {
            .kind = wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
            .biz_gen = ai_gen, .rtc_gen = g_live.fg_rtc_gen, .online_gen = g_live.online_gen,
            .book_gen = req->generation, .device_index = req->value,
        };
        if (wechat) {
            const live_wechat_entry_t *w = &g_live.wechats[req->value];
            handoff.has_opaque_ref = w->has_opaque_ref;
            if (w->has_opaque_ref) handoff.opaque_ref = w->opaque_ref;
            else handoff.wechat_contact = g_live.first_wechat;
            live_copy_utf8(handoff.wechat_name, sizeof handoff.wechat_name, w->display_name);
        }
        schedule_handoff_locked(&handoff, NULL, NULL);
    }
    live_sess_leave_operation();
}
#endif

static void handle_ai_tool_command_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *request)
{
    const xiaotai_cloud_ai_method *msg = &request->u.method;
    live_ai_handoff_t handoff = {.biz_gen = biz_gen, .rtc_gen = rtc_gen};
    ai_tool_reply_t reply = {.err_code = -32012, .channel = XIAOTAI_CLOUD_AI_CHANNEL_AUTO};

    live_lock_acquire();
    if (!ai_tool_ready_locked(biz_gen, rtc_gen)) {
        live_lock_release();
        return;
    }
    const ai_routes_t routes = {
        .busy = g_live.ai.transfer == AI_REPLY || !ai_can_handoff(g_live.ai.phase,
                    live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE),
        .online = g_live.cloud_online && g_live.has_cloud_ops && g_live.cloud_session,
#if CORE_ANY_CALL
        .book = {
            .device_count = live_snap_locked()->device_count, .wechat_count = g_live.wechat_entry_count,
            .book_gen = live_snap_locked()->contacts_generation, .online_gen = g_live.online_gen,
            .device_supported = g_live.cloud_ops.call_request && g_live.cloud_ops.rtc_start,
            .peer = peer_locked, .normalize = live_normalize_contact_name, .omitted = omitted_locked,
            .match_first = match_first_locked, .video_direction = direction_locked,
            .route = resolve_route_locked, .copy = live_copy_utf8,
        },
#endif
#if XIAOTAI_FEATURE_ROOM
        .room_supported = g_live.cloud_ops.room_join && g_live.cloud_ops.room_assignment &&
                          g_live.cloud_ops.room_connect && g_live.cloud_ops.rtc_start,
        .online_gen = g_live.online_gen,
#endif
    };
    ai_resolve_tool(&routes, msg, &handoff, &reply);
    if (reply.err_status) {
        live_lock_release();
        send_ai_tool_error_owner(biz_gen, rtc_gen, request, reply.err_code, reply.err_status, reply.err_message);
        xiaotai_live_wipe(&handoff, sizeof handoff);
        return;
    }

    schedule_handoff_locked(&handoff, request, &reply);
}

/* The last step of a start: the server has accepted, open the audio. */
void live_sess_ai_start_pump_owner(uint64_t rtc_gen)
{
    live_lock_acquire();
    const uint64_t biz_gen = live_snap_locked()->ai.generation;
    const bool waiting = g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING;
    live_lock_release();
    if (!waiting || !live_opening_owner(rtc_gen, OPEN_ACCEPT)) return;

    const xiaotai_err_t perr = live_sess_busy_can_run(LIVE_BUSY_PUMP, rtc_gen)
        ? live_sess_start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_AI, LIVE_VIDEO_STREAM_NONE)
        : XIAOTAI_ERR_INVALID_STATE;
    if (live_sess_busy_later_owner(LIVE_BUSY_PUMP, rtc_gen, perr)) return;
    if (perr != XIAOTAI_OK)
        live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
    ai_pump_result(biz_gen, rtc_gen, perr);
}

static void handle_caption_locked(const xiaotai_cloud_ai_caption *msg)
{
    if ((msg->from_ai && g_live.ai.phase == AI_CUT) || g_live.ai.drain_deadline) return;
    if (!live_view_caption_locked(msg)) return;
    /* Recognition updates the transcript independently of playback. */
    if (msg->from_ai) {
        (void)ai_step(&g_live.ai.phase, AI_CAPTION);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_SPEAKING);
    }
    live_publish_locked();
}

static void finish_ai_round_owner(uint64_t biz, uint64_t rtc, bool interrupt)
{
    /* The owner holds this RTC generation until leave_operation. Never
     * wait for an in-flight output write under the business lock. */
    if (interrupt) {
        const xiaotai_live_media_ops_t *media = live_media_ops();
        if (media->flush_playback) {
            const xiaotai_media_status_t status = media->flush_playback(rtc);
            if (status != XIAOTAI_MEDIA_OK) XIAOTAI_LOGW(LIVE_TAG, "ai flush playback: %d", (int)status);
        }
    }
    live_lock_acquire();
    const bool current = live_snap_locked()->ai.generation == biz && g_live.fg_rtc_gen == rtc;
    if (current) {
        (void)ai_step(&g_live.ai.phase, interrupt ? AI_INTERRUPT : AI_END_ROUND);
        if (interrupt) {
            live_view_clear_caption_locked();
            live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        } else {
            live_view_finish_caption_locked();
        }
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_publish_locked();
    }
    live_lock_release();
    /* LISTENING is a protocol state, not a device playout fence. */
    if (current) (void)live_opening_owner(rtc, interrupt ? OPEN_CUT : OPEN_END);
}

static void accept_owner(uint64_t biz_gen, uint64_t rtc, const xiaotai_cloud_ai_packet *turn)
{
    live_lock_acquire();
    if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == rtc) {
        live_sess_cancel_ai_handshake_timer_locked();
        g_live.ai.interrupt = *turn;
    }
    live_lock_release();
    live_sess_ai_start_pump_owner(rtc);
}

static void caption_owner(uint64_t biz_gen, uint64_t rtc, const xiaotai_cloud_ai_caption *caption)
{
    live_lock_acquire();
    if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == rtc) {
        handle_caption_locked(caption);
    }
    live_lock_release();
}

static void begin_owner(uint64_t biz_gen, uint64_t rtc)
{
    /* A local tap and the worker sending it are separated by a
     * queue. Flush any tail admitted in between before BEGIN is
     * acknowledged to the transport. No device I/O under live_lock. */
    live_lock_acquire();
    bool cut = g_live.ai.phase == AI_CUT && g_live.fg_rtc_gen == rtc;
    live_lock_release();
    if (cut && live_media_ops()->flush_playback)
        (void)live_media_ops()->flush_playback(rtc);
    live_lock_acquire();
    if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == rtc) {
        if (g_live.ai.phase == AI_CUT) {
            (void)ai_step(&g_live.ai.phase, AI_BEGIN);
            live_publish_locked();
        }
        live_view_finish_caption_locked();
        if (g_live.ai.round_started) {
            live_view_count_rounds_locked();
            live_publish_locked();
        } else {
            g_live.ai.round_started = true;
        }
    }
    live_lock_release();
    (void)live_opening_owner(rtc, OPEN_BEGIN);
}

/* Owner-serialized single decode buffers (avoids >4 KiB stack allocation;
 * pure task-context data safe for external PSRAM BSS placement on ESP32-S3). */
static xiaotai_cloud_ai_message s_ai_wire_msg;
static xiaotai_cloud_ai_scratch_t s_ai_scratch;
static xiaotai_cloud_ai_packet s_ai_turn;

void live_sess_ai_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    if (!live_sess_enter_operation()) return;
    ai_rx_t rx = {0};

    live_lock_acquire();
    const bool talking = live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING &&
                         g_live.call.rtc_gen && g_live.call.rtc_gen == ev->generation;
    if (talking) {
        rx.biz = live_snap_locked()->call.generation;
        rx.acknowledged = true;
    } else if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_IDLE ||
        g_live.fg_rtc_gen == 0U ||
        g_live.fg_rtc_gen != ev->generation) {
        live_lock_release();
        live_diag_count_stale();
        live_sess_leave_operation();
        return;
    } else {
        rx.biz = live_snap_locked()->ai.generation;
        rx.sent = g_live.ai.phase != AI_CONNECTING;
        rx.acknowledged = ai_handshake_complete(g_live.ai.phase);
        if (!rx.acknowledged) memcpy(rx.request_id, g_live.ai.request_id, sizeof rx.request_id);
    }
#if LIVE_LOCAL_WORKERS
    /* Do not let late commands flush the farewell or restart work during drain. */
    const bool gated = !talking && g_live_variant.opening_limit_ms;
    if (gated && g_live.ai.drain_deadline) {
        live_lock_release();
        live_sess_leave_operation();
        return;
    }
    rx.handing_off = gated && (g_live.ai.transfer == AI_REPLY ||
                               live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING);
#endif
    live_lock_release();
    rx.talking = talking;
    static const ai_command_ops_t commands = {
        .accept = accept_owner, .caption = caption_owner, .begin = begin_owner, .finish = finish_ai_round_owner,
        .drain = live_local_drain_ai_owner, .sound = apply_ai_sound_owner, .handoff = handle_ai_tool_command_owner,
        .reply = send_ai_tool_reply_owner, .error = send_ai_tool_error_owner,
#if CORE_ANY_CALL
        .hangup = live_sess_call_hangup_action_owner,
#endif
    };
    ai_receive(&commands, &rx, &g_xiaotai_product_policy.interaction.voice, ev,
               &s_ai_scratch, &s_ai_wire_msg, &s_ai_turn);
    live_sess_leave_operation();
}
#endif
