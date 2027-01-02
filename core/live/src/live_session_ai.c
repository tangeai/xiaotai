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

    xiaotai_err_t err = sound
        ? xiaotai_cloud_ai_sound_reply(msg, error_code, status, message, sound, &op.packet)
        : xiaotai_cloud_ai_tool_reply(msg, !error_code, error_code, status, message,
                                      XIAOTAI_CLOUD_AI_CHANNEL_AUTO, NULL, NULL, &op.packet);
    if (!err) err = live_sess_enqueue_ai_io(&op);
    if (err) XIAOTAI_LOGW(LIVE_TAG, "ai tool reply failed: err=%d", (int)err);
}

static void send_ai_tool_error_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *msg,
                                     int32_t error_code, const char *status, const char *message)
{
    send_ai_tool_reply_owner(biz_gen, rtc_gen, msg, error_code, status, message, NULL);
}

#if XIAOTAI_FEATURE_ROOM
static bool is_four_ascii_digits(const char *s)
{
    if (!s) return false;
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_PASSWORD_DIGITS; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] == '\0';
}
#endif

#if CORE_ANY_CALL
static bool device_matches(const live_device_entry_t *device, const xiaotai_cloud_ai_method *msg,
                           const char *wanted_name, bool *by_name)
{
    if (!wanted_name) return !strcmp(device->id, msg->target_id);
    if (msg->target_id[0] && strcmp(device->id, msg->target_id)) return false;
    char norm[65] = {0};
    *by_name = live_normalize_contact_name(device->name, norm, sizeof norm) && !strcmp(norm, wanted_name);
    return *by_name || (!msg->target_id[0] && !strcmp(device->id, msg->target_name));
}
#endif

typedef struct {
    const char *err_status;
    const char *err_message;
    int32_t err_code;
    xiaotai_cloud_ai_channel channel;
    char target_id[65];
    char matched_name[65];
    char message[96];
} tool_reply_t;

#if CORE_ANY_CALL
typedef struct {
    size_t matches;
    bool matched_wechat;
    bool matched_by_name;
    bool left_out;
    uint16_t matched_idx;
    xiaotai_cloud_service_peer_match first;
} contact_match_t;

static contact_match_t match_contact_locked(const xiaotai_cloud_ai_method *msg,
                                            const char *wanted_name, bool has_id)
{
    contact_match_t result = {0};
    const bool devices = msg->channel != XIAOTAI_CLOUD_AI_CHANNEL_WECHAT &&
                         (msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO ? XIAOTAI_FEATURE_VIDEO_CALL : XIAOTAI_FEATURE_CALL);
    const bool wechat = XIAOTAI_FEATURE_WECHAT && msg->channel != XIAOTAI_CLOUD_AI_CHANNEL_DEVICE;
    if (devices) {
        for (uint16_t i = 0U; i < live_snap_locked()->device_count; ++i) {
            bool by_name = false;
            if (device_matches(&g_live.devices[i], msg, wanted_name, &by_name)) {
                ++result.matches;
                if (result.matches == 1U) {
                    result.matched_wechat = false;
                    result.matched_by_name = by_name;
                    result.matched_idx = i;
                }
            }
        }
    }
    if (wechat) {
        const char *id = has_id ? msg->target_id : msg->target_name;
        if (g_live.cloud_ops.match_peer) result.first = g_live.cloud_ops.match_peer(&g_live.first_wechat, id);
        for (uint16_t j = 0U; j < g_live.wechat_entry_count; ++j) {
            const live_wechat_entry_t *w = &g_live.wechats[j];
            const bool id_match = strcmp(w->id, id) == 0 || (w->legacy_first && result.first.matches);
            bool hit = id_match;
            bool by_name = false;
            if (wanted_name) {
                char norm[65] = {0};
                by_name = live_normalize_contact_name(w->display_name, norm, sizeof norm) &&
                          strcmp(norm, wanted_name) == 0;
                hit = has_id ? (by_name && id_match) : (by_name || id_match);
            }
            if (hit) {
                ++result.matches;
                if (result.matches == 1U) {
                    result.matched_wechat = true;
                    result.matched_by_name = by_name;
                    result.matched_idx = j;
                }
            }
        }
    }

    /* The book may hold more contacts than are kept here. */
    result.left_out =
        result.matches == 1U && result.matched_by_name && !has_id &&
        ((devices && live_name_left_out(&g_live.left_out_devices, wanted_name)) ||
         (wechat && live_name_left_out(&g_live.left_out_wechats, wanted_name)));
    return result;
}

static void resolve_call_locked(const xiaotai_cloud_ai_method *msg, live_ai_handoff_t *handoff, tool_reply_t *reply)
{
    char wanted_name[65] = {0};
    const bool has_name = msg->target_name[0] != '\0' &&
                          live_normalize_contact_name(msg->target_name, wanted_name, sizeof wanted_name);
    const bool has_id = msg->target_id[0] != '\0';
    if (!has_name && !has_id) {
        reply->err_code = -32602;
        reply->err_status = "invalid_params";
        reply->err_message = "缺少呼叫目标联系人";
    } else if (live_snap_locked()->contacts_generation == 0U) {
        reply->err_status = "not_found";
        reply->err_message = "联系人列表尚未同步";
    } else {
        const contact_match_t match = match_contact_locked(msg, has_name ? wanted_name : NULL, has_id);
        const uint16_t matched_idx = match.matched_idx;
        const bool matched_wechat = match.matched_wechat;
        if (match.matches == 0U) {
            reply->err_status = "not_found";
            reply->err_message = "未找到这个联系人";
        } else if (match.matches > 1U || match.left_out) {
            reply->err_status = "ambiguous_target";
            reply->err_message = "找到多个同名联系人，请说明设备或微信联系人";
        } else if (msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO &&
                   !live_video_direction(live_dial_video_locked(
                       matched_wechat ? XIAOTAI_UI_WECHAT_VIDEO_DIAL : XIAOTAI_UI_VIDEO_DIAL, matched_idx))) {
            reply->err_status = "unsupported";
            reply->err_message = "双方没有匹配的视频能力";
        } else if (matched_wechat) {
            const live_wechat_entry_t *w = &g_live.wechats[matched_idx];
            const bool can_opaque = w->has_opaque_ref && g_live.cloud_ops.voip_call_by_ref != NULL;
            const bool can_legacy = w->legacy_first && match.first.routable && g_live.cloud_ops.voip_call;
            if (!g_live.cloud_ops.voip_cancel || (!g_live.cloud_ops.voip_call && !g_live.cloud_ops.voip_call_by_ref)) {
                reply->err_status = "unsupported";
                reply->err_message = "当前不支持微信通话";
            } else if (!can_opaque && !can_legacy) {
                reply->err_status = "route_unavailable";
                reply->err_message = "该微信联系人缺少完整呼叫路由信息";
            } else {
                const char *wname = w->display_name;
                handoff->kind = LIVE_AI_HANDOFF_WECHAT_CALL;
                handoff->book_gen = live_snap_locked()->contacts_generation;
                handoff->online_gen = g_live.online_gen;
                handoff->has_opaque_ref = can_opaque;
                if (can_opaque) {
                    handoff->opaque_ref = w->opaque_ref;
                } else {
                    handoff->wechat_contact = g_live.first_wechat;
                }
                live_copy_utf8(handoff->wechat_name, sizeof handoff->wechat_name, wname);
                handoff->device_index = matched_idx;
                handoff->video = XIAOTAI_FEATURE_VIDEO_CALL && msg->media != XIAOTAI_CLOUD_AI_MEDIA_AUDIO &&
                    live_video_direction(live_dial_video_locked(XIAOTAI_UI_WECHAT_VIDEO_DIAL, matched_idx));
                reply->channel = XIAOTAI_CLOUD_AI_CHANNEL_WECHAT;
                live_copy_utf8(reply->matched_name, sizeof reply->matched_name, wname);
                snprintf(reply->message, sizeof reply->message, "正在呼叫%s",
                         reply->matched_name[0] ? reply->matched_name : "微信联系人");
            }
        } else {
            const live_device_entry_t *d = &g_live.devices[matched_idx];
            if (d->online_known && !d->online) {
                reply->err_status = "offline";
                reply->err_message = "该设备联系人当前不在线";
            } else if (!g_live.cloud_ops.call_request || !g_live.cloud_ops.rtc_start) {
                reply->err_status = "unsupported";
                reply->err_message = "当前不支持设备通话";
            } else {
                handoff->kind = LIVE_AI_HANDOFF_DEVICE_CALL;
                handoff->book_gen = live_snap_locked()->contacts_generation;
                handoff->online_gen = g_live.online_gen;
                handoff->device_index = matched_idx;
                handoff->video = msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO;
                reply->channel = XIAOTAI_CLOUD_AI_CHANNEL_DEVICE;
                live_copy_utf8(reply->target_id, sizeof reply->target_id, d->id);
                live_copy_utf8(reply->matched_name, sizeof reply->matched_name,
                               d->name[0] ? d->name : d->id);
                snprintf(reply->message, sizeof reply->message, "正在呼叫%s", reply->matched_name);
            }
        }
    }
}
#endif

static bool voice_has_prefix(const char *name, const char *lowercase_prefix)
{
    while (*lowercase_prefix) {
        char c = *name++;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c != *lowercase_prefix++) return false;
    }
    return true;
}

/* Prefix matching protects against ambiguous aliases. Only complete names
 * can authorize a state transition, even with an explicit allow bit. */
static uint32_t voice_intent(const char *name, bool exact)
{
    static const struct {
        uint32_t intent;
        const char *names[12];
    } groups[] = {
        {XIAOTAI_VOICE_INTENT_CALL_HANGUP, {"hangup", "hang_up", "end_call", "call_hangup",
            "stop_call", "disconnect_call", "terminate_call", "close_call", "voip_hangup",
            "wechat_hangup", "device_hangup"}},
        {XIAOTAI_VOICE_INTENT_ROOM_LEAVE, {"leave_room", "exit_room", "room_leave", "room_exit",
            "quit_room", "leave_intercom", "exit_intercom"}},
        {XIAOTAI_VOICE_INTENT_ROOM_CREATE, {"create_room", "room_create"}},
        {XIAOTAI_VOICE_INTENT_ROOM_PTT, {"room_ptt", "start_ptt", "ptt"}},
        {XIAOTAI_VOICE_INTENT_PROVISIONING, {"provisioning", "start_provisioning", "reprovision"}},
        {XIAOTAI_VOICE_INTENT_FACTORY_RESET, {"factory_reset", "reset_device"}},
        {XIAOTAI_VOICE_INTENT_CALL_ANSWER, {"call_answer", "answer_call"}},
        {XIAOTAI_VOICE_INTENT_CALL_REJECT, {"call_reject", "reject_call"}},
        {XIAOTAI_VOICE_INTENT_CALL_CONTACT, {"call_contact", "call_device", "device_call", "call_wechat",
            "wechat_call", "voip_call", "call_voip_contact", "start_voip_call", "start_device_call",
            "call_intent", "ai_call_intent"}},
        {XIAOTAI_VOICE_INTENT_ROOM_JOIN, {"join_room", "room_join", "enter_room", "join_intercom"}},
        {XIAOTAI_VOICE_INTENT_VOLUME, {"volume", "set_volume", "mute", "unmute", "set_mute"}},
        {XIAOTAI_VOICE_INTENT_AI_TALK, {"ai_talk", "ai_start", "ai_stop"}},
    };
    for (size_t i = 0; i < sizeof groups / sizeof *groups; ++i) {
        for (size_t j = 0; groups[i].names[j]; ++j) {
            const char *alias = groups[i].names[j];
            if (voice_has_prefix(name, alias) && (!exact || !name[strlen(alias)])) return groups[i].intent;
        }
    }
    if (voice_has_prefix(name, "call") && !name[4]) return XIAOTAI_VOICE_INTENT_CALL_CONTACT;
    return 0;
}

static bool voice_tool_allowed(const xiaotai_cloud_ai_method *msg)
{
    const xiaotai_voice_policy_t *p = &g_xiaotai_product_policy.interaction.voice;
    if (p->enabled_mode == XIAOTAI_POLICY_DISABLED || msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN)
        return false;
    uint32_t intents = 0;
    if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT) intents |= XIAOTAI_VOICE_INTENT_CALL_CONTACT;
    if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM) intents |= XIAOTAI_VOICE_INTENT_ROOM_JOIN;
    for (size_t i = 0; i < msg->action_count; ++i) intents |= voice_intent(msg->actions[i], false);
    const uint32_t safe = XIAOTAI_VOICE_INTENT_CALL_CONTACT | XIAOTAI_VOICE_INTENT_ROOM_JOIN |
                          XIAOTAI_VOICE_INTENT_VOLUME | XIAOTAI_VOICE_INTENT_AI_TALK;
    return !(intents & p->forbidden_intents_mask) && !(intents & ~(safe | p->allowed_intents_mask));
}

static bool forward_skill(const xiaotai_cloud_ai_method *msg)
{
    if (!g_xiaotai_product_policy.interaction.voice.custom_skills_passthrough ||
        msg->action_count != 1 || voice_intent(msg->actions[0], false)) return false;
    xiaotai_args_t args = {0};
    const size_t size = strlen(msg->actions[0]);
    if (!size || size >= sizeof args.text) return false;
    memcpy(args.text, msg->actions[0], size + 1);
    return !xiaotai_event_emit("product.custom_skill", &args, msg->raw_params_json, msg->raw_params_size);
}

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

    /* Preserve the other control from the device, even if the UI is stale.
     * Publish and save only the effective pair after a successful readback. */
    unsigned volume;
    bool muted;
    if (!ready || !media.get_output || !media.set_output ||
        media.get_output(&volume, &muted) != XIAOTAI_MEDIA_OK || volume > 100U) return false;
    if (sound->has_volume) volume = sound->volume;
    if (sound->has_muted) muted = sound->muted;
    if (media.set_output(volume, muted) != XIAOTAI_MEDIA_OK ||
        media.get_output(&volume, &muted) != XIAOTAI_MEDIA_OK || volume > 100U) return false;

    *sound = (xiaotai_cloud_ai_sound){.has_volume = true, .volume = volume, .has_muted = true, .muted = muted};
    live_lock_acquire();
    live_view_output_locked(XIAOTAI_MEDIA_OK, volume, muted);
    live_publish_locked();
    live_lock_release();
    if (!hooks.on_setting_changed) return true;
    const xiaotai_err_t level = hooks.on_setting_changed(XIAOTAI_UI_SETTING_VOLUME, volume, hooks.ctx);
    const xiaotai_err_t speaker = hooks.on_setting_changed(XIAOTAI_UI_SETTING_SPEAKER_ENABLED, !muted, hooks.ctx);
    return !level && !speaker;
}

static bool handle_ai_sound_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *request)
{
    xiaotai_cloud_ai_sound sound;
    const xiaotai_cloud_ai_sound_status status = xiaotai_cloud_ai_sound_args(request, &sound);
    if (status == XIAOTAI_CLOUD_AI_SOUND_NONE) return false;
    if (status != XIAOTAI_CLOUD_AI_SOUND_VALID)
        send_ai_tool_reply_owner(biz_gen, rtc_gen, request, -32602, "invalid_params", "声音参数无效", &sound);
    else if (!apply_ai_sound_owner(biz_gen, rtc_gen, &sound))
        send_ai_tool_reply_owner(biz_gen, rtc_gen, request, -32012, "failed", "声音设置失败", &sound);
    else
        send_ai_tool_reply_owner(biz_gen, rtc_gen, request, 0, "ok", "声音已设置", &sound);
    return true;
}

/* Consumes the locked decision and releases live_lock. UI dials use the
 * same no-reply path as a voice notification, including rollback on enqueue failure. */
static void schedule_handoff_locked(live_ai_handoff_t *handoff, const xiaotai_cloud_ai_message *request,
                                    const tool_reply_t *reply)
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

    if (request && request->u.method.reply_required) {
        if (xiaotai_cloud_ai_tool_reply(request, true, 0, "ok", reply->message, reply->channel,
                                        reply->target_id[0] ? reply->target_id : NULL,
                                        reply->matched_name[0] ? reply->matched_name : NULL, &op.packet) != XIAOTAI_OK) {
            live_lock_release();
            xiaotai_live_wipe(handoff, sizeof *handoff);
            return;
        }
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
        XIAOTAI_LOGW(LIVE_TAG, "ai handoff enqueue failed: gen=%llu err=%d",
                     (unsigned long long)biz_gen, (int)qerr);
        return;
    }
    /* Arm owner watchdog timer so a saturated xiaotai_run queue can never leave
     * the session wedged in ENDING once ai_io_worker completes. */
    live_sess_arm_drain_retry_owner();
    XIAOTAI_LOGI(LIVE_TAG, "ai handoff scheduled: gen=%llu rtc_gen=%llu kind=%d",
                 (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)kind);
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
    switch (msg->tool_kind) {
    case XIAOTAI_CLOUD_AI_TOOL_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool invalid params rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        send_ai_tool_error_owner(biz_gen, rtc_gen, request, -32602, "invalid_params", "语音指令参数无效");
        return;
    case XIAOTAI_CLOUD_AI_TOOL_ACTION:
        if (forward_skill(msg)) {
            send_ai_tool_reply_owner(biz_gen, rtc_gen, request, 0, "queued", "已提交", NULL);
            return;
        }
        /* fall through */
    case XIAOTAI_CLOUD_AI_TOOL_UNKNOWN:
        send_ai_tool_error_owner(biz_gen, rtc_gen, request, -32601, "unsupported", "不支持的设备动作");
        return;
    case XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT:
    case XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM:
        break;
    default:
        return;
    }

    if ((msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM && !XIAOTAI_FEATURE_ROOM) ||
        (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT &&
         (!CORE_ANY_CALL || (msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO && !XIAOTAI_FEATURE_VIDEO_CALL)))) {
        send_ai_tool_error_owner(biz_gen, rtc_gen, request, -32601, "unsupported", "不支持的设备动作");
        return;
    }

    live_ai_handoff_t handoff = {.biz_gen = biz_gen, .rtc_gen = rtc_gen};
    tool_reply_t reply = {.err_code = -32012, .channel = XIAOTAI_CLOUD_AI_CHANNEL_AUTO};

    live_lock_acquire();
    if (!ai_tool_ready_locked(biz_gen, rtc_gen)) {
        live_lock_release();
        return;
    }
    if (g_live.ai.transfer == AI_REPLY || !ai_can_handoff(g_live.ai.phase,
            live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE)) {
        reply.err_status = "busy";
        reply.err_message = "设备当前正忙，无法执行语音控制";
    } else if (!g_live.cloud_online || !g_live.has_cloud_ops || !g_live.cloud_session) {
        reply.err_status = "offline";
        reply.err_message = "设备当前未在线";
    } else if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT) {
#if CORE_ANY_CALL
        resolve_call_locked(msg, &handoff, &reply);
#endif
    } else {
#if XIAOTAI_FEATURE_ROOM
        /* XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM: align strictly with ④a cloud_requests.c
         * contract which currently requires a 4-digit room password. Reject missing
         * password up front rather than replying ok and failing downstream. */
        if (!is_four_ascii_digits(msg->room_password)) {
            reply.err_code = -32602;
            reply.err_status = "password_required";
            reply.err_message = "请提供 4 位数字房间密码";
        } else if (!g_live.cloud_ops.room_join || !g_live.cloud_ops.room_assignment ||
                   !g_live.cloud_ops.room_connect || !g_live.cloud_ops.rtc_start) {
            reply.err_status = "unsupported";
            reply.err_message = "当前不支持语音加入房间";
        } else {
            handoff.kind = LIVE_AI_HANDOFF_ROOM_JOIN;
            handoff.online_gen = g_live.online_gen;
            memcpy(handoff.room_code, msg->room_code, sizeof handoff.room_code);
            memcpy(handoff.room_password, msg->room_password, sizeof handoff.room_password);
            snprintf(reply.message, sizeof reply.message, "正在加入房间%s", handoff.room_code);
        }
#endif
    }

    if (reply.err_status) {
        live_lock_release();
        send_ai_tool_error_owner(biz_gen, rtc_gen, request, reply.err_code, reply.err_status, reply.err_message);
        xiaotai_live_wipe(&handoff, sizeof handoff);
        return;
    }

    schedule_handoff_locked(&handoff, request, &reply);
}

static bool authorize_ai_tool_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *request)
{
    if (voice_tool_allowed(&request->u.method)) return true;
    XIAOTAI_LOGW(LIVE_TAG, "ai tool forbidden rejected: gen=%llu rtc_gen=%llu",
                 (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
    send_ai_tool_error_owner(biz_gen, rtc_gen, request, -32003, "forbidden", "该操作不允许通过语音控制");
    return false;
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
    if (perr != XIAOTAI_OK) {
        live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
        live_sess_fail_ai_session_owner(biz_gen, rtc_gen, "pump_start", perr, true, XIAOTAI_UI_AI_START_ERROR_MEDIA);
        return;
    }
    bool activated = false;
    int64_t start = 0, accepted = 0;
    live_lock_acquire();
    if (live_snap_locked()->ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen &&
        live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
        (void)ai_step(&g_live.ai.phase, AI_ACCEPT);
        g_live.ai.request_id[0] = '\0';
        g_live.ai.round_started = false;
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
        live_view_set_ai_phase_locked(XIAOTAI_UI_AI_LISTENING);
        live_view_set_ai_speaker_locked(XIAOTAI_UI_SPEAKER_NONE);
        start = g_live.ai.start_us;
        accepted = xiaotai_time_us();
        g_live.ai.start_us = accepted;
        live_view_count_rounds_locked();
        live_publish_locked();
        activated = true;
    }
    live_lock_release();
    if (activated) {
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session accepted: gen=%llu rtc_gen=%llu t_start=%lld t_accepted=%lld elapsed_us=%lld",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen,
                     (long long)start, (long long)accepted, (long long)(accepted - start));
    }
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

static void handle_call_voice_owner(uint64_t gen, const xiaotai_cloud_ai_message *message)
{
#if CORE_ANY_CALL
    const xiaotai_cloud_ai_method *method = &message->u.method;
    if (message->kind == XIAOTAI_CLOUD_AI_METHOD && method->tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION &&
        method->action_count == 1 && voice_tool_allowed(method) &&
        voice_intent(method->actions[0], true) == XIAOTAI_VOICE_INTENT_CALL_HANGUP)
        live_sess_call_hangup_action_owner(gen);
#else
    (void)gen;
    (void)message;
#endif
}

static void finish_ai_round_owner(uint64_t biz, uint64_t rtc, bool interrupt)
{
    /* The owner holds this RTC generation until leave_operation. Never
     * wait for an in-flight output write under the business lock. */
    const int64_t trigger = interrupt ? xiaotai_time_us() : 0;
    xiaotai_media_status_t status = XIAOTAI_MEDIA_UNSUPPORTED;
    if (interrupt) {
        const xiaotai_live_media_ops_t *media = live_media_ops();
        if (media->flush_playback) status = media->flush_playback(rtc);
    }
    live_lock_acquire();
    const bool current = live_snap_locked()->ai.generation == biz && g_live.fg_rtc_gen == rtc;
    const bool first = current && interrupt && g_live.ai.phase != AI_CUT;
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
    if (first) live_diag_ai_interrupt(rtc, "barge_in", trigger, status);
    if (interrupt && status != XIAOTAI_MEDIA_OK && status != XIAOTAI_MEDIA_UNSUPPORTED)
        XIAOTAI_LOGW(LIVE_TAG, "ai flush playback: %d", (int)status);
    /* LISTENING is a protocol state, not a device playout fence. */
    if (current) (void)live_opening_owner(rtc, interrupt ? OPEN_CUT : OPEN_END);
}

/* Owner-serialized single decode buffers (avoids >4 KiB stack allocation;
 * pure task-context data safe for external PSRAM BSS placement on ESP32-S3). */
static xiaotai_cloud_ai_message s_ai_wire_msg;
static xiaotai_cloud_ai_scratch_t s_ai_scratch;
static xiaotai_cloud_ai_packet s_ai_turn;

void live_sess_ai_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    if (!live_sess_enter_operation()) return;

    uint64_t biz_gen = 0U;
    bool handshake_sent = false;
    bool handshake_acked = false;
    char req_id[XIAOTAI_CLOUD_AI_REQUEST_ID_MAX] = {0};

    live_lock_acquire();
    const bool talking = live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING &&
                         g_live.call.rtc_gen && g_live.call.rtc_gen == ev->generation;
    if (talking) {
        biz_gen = live_snap_locked()->call.generation;
        handshake_acked = true;
    } else if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_IDLE ||
        g_live.fg_rtc_gen == 0U ||
        g_live.fg_rtc_gen != ev->generation) {
        live_lock_release();
        live_diag_count_stale();
        live_sess_leave_operation();
        return;
    } else {
        biz_gen = live_snap_locked()->ai.generation;
        handshake_sent = g_live.ai.phase != AI_CONNECTING;
        handshake_acked = ai_handshake_complete(g_live.ai.phase);
        if (!handshake_acked) memcpy(req_id, g_live.ai.request_id, sizeof req_id);
    }
#if LIVE_LOCAL_WORKERS
    /* Do not let late commands flush the farewell or restart work during drain. */
    const bool gated = !talking && g_live_variant.opening_limit_ms;
    if (gated && g_live.ai.drain_deadline) {
        live_lock_release();
        live_sess_leave_operation();
        return;
    }
    const bool handing_off = gated && (g_live.ai.transfer == AI_REPLY ||
                                        live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING);
#endif
    live_lock_release();

    const size_t size = ev->size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX
                            ? (size_t)ev->size
                            : (size_t)XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX;
    (void)xiaotai_cloud_ai_read((const char *)ev->data, size, handshake_acked ? NULL : req_id,
                                LIVE_AI_AUDIO_MODE, &s_ai_scratch, &s_ai_wire_msg,
                                handshake_acked ? NULL : &s_ai_turn);

    if (talking) {
        handle_call_voice_owner(biz_gen, &s_ai_wire_msg);
        goto cleanup;
    }
#if LIVE_LOCAL_WORKERS
    if (handing_off && (s_ai_wire_msg.kind == XIAOTAI_CLOUD_AI_ROUND_START ||
                        s_ai_wire_msg.kind == XIAOTAI_CLOUD_AI_ROUND_END ||
                        s_ai_wire_msg.kind == XIAOTAI_CLOUD_AI_INTERRUPT)) goto cleanup;
#endif
    switch (s_ai_wire_msg.kind) {
    case XIAOTAI_CLOUD_AI_ACCEPTED: {
        if (!handshake_sent || handshake_acked) break;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            live_sess_cancel_ai_handshake_timer_locked();
            g_live.ai.interrupt = s_ai_turn;
        }
        live_lock_release();
        live_sess_ai_start_pump_owner(ev->generation);
        break;
    }
    case XIAOTAI_CLOUD_AI_REFUSED:
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_refused",
                                        XIAOTAI_ERR_INVALID_RESPONSE, true, XIAOTAI_UI_AI_START_ERROR_CONNECT);
        break;
    case XIAOTAI_CLOUD_AI_UNSUPPORTED:
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported_audio",
                                        XIAOTAI_ERR_NOT_SUPPORTED, true, XIAOTAI_UI_AI_START_ERROR_MEDIA);
        break;
    case XIAOTAI_CLOUD_AI_CAPTION:
        if (!handshake_acked) break;
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            handle_caption_locked(&s_ai_wire_msg.u.caption);
        }
        live_lock_release();
        break;
    case XIAOTAI_CLOUD_AI_ROUND_START:
        if (!handshake_acked) break;
        /* A local tap and the worker sending it are separated by a
         * queue. Flush any tail admitted in between before BEGIN is
         * acknowledged to the transport. No device I/O under live_lock. */
        live_lock_acquire();
        bool cut = g_live.ai.phase == AI_CUT && g_live.fg_rtc_gen == ev->generation;
        live_lock_release();
        if (cut && live_media_ops()->flush_playback)
            (void)live_media_ops()->flush_playback(ev->generation);
        live_lock_acquire();
        if (live_snap_locked()->ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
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
        (void)live_opening_owner(ev->generation, OPEN_BEGIN);
        break;
    case XIAOTAI_CLOUD_AI_ROUND_END:
    case XIAOTAI_CLOUD_AI_INTERRUPT:
        if (handshake_acked)
            finish_ai_round_owner(biz_gen, ev->generation, s_ai_wire_msg.kind == XIAOTAI_CLOUD_AI_INTERRUPT);
        break;
    case XIAOTAI_CLOUD_AI_END:
        if (!handshake_acked) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "early_end", XIAOTAI_ERR_INVALID_RESPONSE,
                                            true, XIAOTAI_UI_AI_START_ERROR_CONNECT);
            break;
        }
        XIAOTAI_LOGI(LIVE_TAG, "ai remote end_session: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                     (unsigned long long)ev->generation);
        if (live_local_drain_ai_owner(ev->generation)) break;
        (void)live_sess_teardown_fg_activity_owner();
        break;
    case XIAOTAI_CLOUD_AI_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai invalid command: gen=%llu rtc_gen=%llu size=%u",
                     (unsigned long long)biz_gen, (unsigned long long)ev->generation, (unsigned)size);
        break;
    case XIAOTAI_CLOUD_AI_METHOD:
        if (!handshake_acked || !authorize_ai_tool_owner(biz_gen, ev->generation, &s_ai_wire_msg)) break;
        /* Handle sound before custom skills and outside the large handoff stack frame. */
        if (s_ai_wire_msg.u.method.tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION &&
            handle_ai_sound_owner(biz_gen, ev->generation, &s_ai_wire_msg)) break;
        handle_ai_tool_command_owner(biz_gen, ev->generation, &s_ai_wire_msg);
        break;
    case XIAOTAI_CLOUD_AI_OTHER_REPLY:
    default:
        break;
    }
cleanup:
    if (!handshake_acked) xiaotai_live_wipe(&s_ai_turn, sizeof s_ai_turn);
    xiaotai_live_wipe(&s_ai_wire_msg, sizeof s_ai_wire_msg);
    xiaotai_live_wipe(&s_ai_scratch, sizeof s_ai_scratch);
    live_sess_leave_operation();
}
#endif
