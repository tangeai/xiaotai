// SPDX-License-Identifier: MIT
#include "../../internal/ai_domain.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"

#define LIVE_TAG "live_session"

#if XIAOTAI_FEATURE_AI_TALK
#if XIAOTAI_FEATURE_ROOM
static bool is_four_ascii_digits(const char *s)
{
    if (!s) return false;
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_PASSWORD_DIGITS; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] == '\0';
}

static void ai_resolve_room(const xiaotai_cloud_ai_method *msg, bool supported, uint64_t online,
                            live_ai_handoff_t *handoff, ai_tool_reply_t *reply)
{
    /* XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM: align strictly with ④a cloud_requests.c
     * contract which currently requires a 4-digit room password. Reject missing
     * password up front rather than replying ok and failing downstream. */
    if (!is_four_ascii_digits(msg->room_password)) {
        reply->err_code = -32602;
        reply->err_status = "password_required";
        reply->err_message = "请提供 4 位数字房间密码";
    } else if (!supported) {
        reply->err_status = "unsupported";
        reply->err_message = "当前不支持语音加入房间";
    } else {
        handoff->kind = LIVE_AI_HANDOFF_ROOM_JOIN;
        handoff->online_gen = online;
        memcpy(handoff->room_code, msg->room_code, sizeof handoff->room_code);
        memcpy(handoff->room_password, msg->room_password, sizeof handoff->room_password);
        snprintf(reply->message, sizeof reply->message, "正在加入房间%s", handoff->room_code);
    }
}
#endif

#if CORE_ANY_CALL
static bool device_matches(const ai_directory_t *book, ai_peer_t device, const xiaotai_cloud_ai_method *msg,
                           const char *wanted_name, bool *by_name)
{
    if (!wanted_name) return !strcmp(device.id, msg->target_id);
    if (msg->target_id[0] && strcmp(device.id, msg->target_id)) return false;
    char norm[65] = {0};
    *by_name = book->normalize(device.name, norm, sizeof norm) && !strcmp(norm, wanted_name);
    return *by_name || (!msg->target_id[0] && !strcmp(device.id, msg->target_name));
}

typedef struct {
    size_t matches;
    bool matched_wechat;
    bool matched_by_name;
    bool left_out;
    uint16_t matched_idx;
    xiaotai_cloud_service_peer_match first;
} contact_match_t;

static contact_match_t match_contact(const ai_directory_t *book, const xiaotai_cloud_ai_method *msg,
                                     const char *wanted_name, bool has_id)
{
    contact_match_t result = {0};
    const bool devices = msg->channel != XIAOTAI_CLOUD_AI_CHANNEL_WECHAT &&
                         (msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO ? XIAOTAI_FEATURE_VIDEO_CALL : XIAOTAI_FEATURE_CALL);
    const bool wechat = XIAOTAI_FEATURE_WECHAT && msg->channel != XIAOTAI_CLOUD_AI_CHANNEL_DEVICE;
    if (devices) {
        for (uint16_t i = 0U; i < book->device_count; ++i) {
            bool by_name = false;
            if (device_matches(book, book->peer(false, i, false), msg, wanted_name, &by_name)) {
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
        result.first = book->match_first(id);
        for (uint16_t j = 0U; j < book->wechat_count; ++j) {
            const ai_peer_t w = book->peer(true, j, result.first.matches);
            const bool id_match = strcmp(w.id, id) == 0 || w.alias_match;
            bool hit = id_match;
            bool by_name = false;
            if (wanted_name) {
                char norm[65] = {0};
                by_name = book->normalize(w.name, norm, sizeof norm) &&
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
        ((devices && book->omitted(false, wanted_name)) ||
         (wechat && book->omitted(true, wanted_name)));
    return result;
}

static void ai_resolve_call(const ai_directory_t *book, const xiaotai_cloud_ai_method *msg,
                            live_ai_handoff_t *handoff, ai_tool_reply_t *reply)
{
    char wanted_name[65] = {0};
    const bool has_name = msg->target_name[0] != '\0' &&
                          book->normalize(msg->target_name, wanted_name, sizeof wanted_name);
    const bool has_id = msg->target_id[0] != '\0';
    if (!has_name && !has_id) {
        reply->err_code = -32602;
        reply->err_status = "invalid_params";
        reply->err_message = "缺少呼叫目标联系人";
    } else if (book->book_gen == 0U) {
        reply->err_status = "not_found";
        reply->err_message = "联系人列表尚未同步";
    } else {
        const contact_match_t match = match_contact(book, msg, has_name ? wanted_name : NULL, has_id);
        const uint16_t matched_idx = match.matched_idx;
        const bool matched_wechat = match.matched_wechat;
        if (match.matches == 0U) {
            reply->err_status = "not_found";
            reply->err_message = "未找到这个联系人";
        } else if (match.matches > 1U || match.left_out) {
            reply->err_status = "ambiguous_target";
            reply->err_message = "找到多个同名联系人，请说明设备或微信联系人";
        } else if (msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO &&
                   !book->video_direction(matched_wechat, matched_idx)) {
            reply->err_status = "unsupported";
            reply->err_message = "双方没有匹配的视频能力";
        } else if (matched_wechat) {
            book->route(matched_idx, match.first.routable, handoff, reply);
            if (!reply->err_status) {
                const ai_peer_t peer = book->peer(true, matched_idx, false);
                const char *wname = peer.name;
                handoff->kind = LIVE_AI_HANDOFF_WECHAT_CALL;
                handoff->book_gen = book->book_gen;
                handoff->online_gen = book->online_gen;
                book->copy(handoff->wechat_name, sizeof handoff->wechat_name, wname);
                handoff->device_index = matched_idx;
                handoff->video = XIAOTAI_FEATURE_VIDEO_CALL && msg->media != XIAOTAI_CLOUD_AI_MEDIA_AUDIO &&
                    book->video_direction(true, matched_idx);
                reply->channel = XIAOTAI_CLOUD_AI_CHANNEL_WECHAT;
                book->copy(reply->matched_name, sizeof reply->matched_name, wname);
                snprintf(reply->message, sizeof reply->message, "正在呼叫%s",
                         reply->matched_name[0] ? reply->matched_name : "微信联系人");
            }
        } else {
            const ai_peer_t d = book->peer(false, matched_idx, false);
            if (d.offline) {
                reply->err_status = "offline";
                reply->err_message = "该设备联系人当前不在线";
            } else if (!book->device_supported) {
                reply->err_status = "unsupported";
                reply->err_message = "当前不支持设备通话";
            } else {
                handoff->kind = LIVE_AI_HANDOFF_DEVICE_CALL;
                handoff->book_gen = book->book_gen;
                handoff->online_gen = book->online_gen;
                handoff->device_index = matched_idx;
                handoff->video = msg->media == XIAOTAI_CLOUD_AI_MEDIA_VIDEO;
                reply->channel = XIAOTAI_CLOUD_AI_CHANNEL_DEVICE;
                book->copy(reply->target_id, sizeof reply->target_id, d.id);
                book->copy(reply->matched_name, sizeof reply->matched_name,
                           d.name[0] ? d.name : d.id);
                snprintf(reply->message, sizeof reply->message, "正在呼叫%s", reply->matched_name);
            }
        }
    }
}
#endif
#endif

ai_reply_action_t ai_reply_action(ai_reply_status_t status)
{
    if (status.cancelled || status.remote_ended || !status.online) return AI_CLOSE;
    return status.failed ? AI_RESTORE : AI_TRANSFER;
}

void live_sess_execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff)
{
#if XIAOTAI_FEATURE_AI_TALK
    if (!handoff || handoff->kind == LIVE_AI_HANDOFF_NONE) return;
    if (!ai_handoff_owner.enter()) return;

    if (handoff->kind == LIVE_AI_HANDOFF_DEVICE_CALL || handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
#if CORE_ANY_CALL
        ai_handoff_owner.call(handoff);
#endif
    } else if (handoff->kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
#if XIAOTAI_FEATURE_ROOM
        ai_handoff_owner.room(handoff);
#endif
    }

    ai_handoff_owner.leave();
#else
    (void)handoff;
#endif
}

void live_sess_flush_pending_ai_handoff_owner(void)
{
#if XIAOTAI_FEATURE_AI_TALK
    const ai_handoff_ops_t *owner = &ai_handoff_owner;
    if (!owner->enter()) return;

    live_ai_handoff_t handoff = {0};
    uint64_t rtc = 0;
    const ai_reply_action_t action = owner->take_reply(&handoff, &rtc);
    switch (action) {
    case AI_RESTORE:
        /* An opening wake may have expired while the reply was in flight. */
        owner->restore(rtc);
        break;
    case AI_TRANSFER:
    case AI_CLOSE:
        if (owner->drain(rtc, handoff.online_gen, action == AI_TRANSFER))
            live_sess_execute_ai_handoff_target_owner(&handoff);
        break;
    case AI_NO_REPLY:
        break;
    }
    xiaotai_live_wipe(&handoff, sizeof handoff);
    owner->leave();
#endif
}

void live_sess_flush_pending_ai_handoff_target_owner(void)
{
#if CORE_ANY_CALL || XIAOTAI_FEATURE_ROOM
    const ai_handoff_ops_t *owner = &ai_handoff_owner;
    if (!owner->enter()) return;

    ai_target_result_t result = {0};
    owner->take_result(&result);
    switch (result.kind) {
#if CORE_ANY_CALL
    case LIVE_AI_HANDOFF_WECHAT_CALL:
    case LIVE_AI_HANDOFF_DEVICE_CALL:
        owner->finish_call(result.kind, result.biz_gen, result.online_gen, result.err, result.call_room);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
    case LIVE_AI_HANDOFF_ROOM_JOIN:
        owner->finish_room(result.biz_gen, result.rtc_gen, result.online_gen, result.err,
                           result.stage, &result.room, &result.access_ref);
        break;
#endif
    default:
        break;
    }
    owner->leave();
#endif
}

#if XIAOTAI_FEATURE_AI_TALK && CORE_ANY_CALL
void ai_dial_args(ai_target_args_t *args, const live_ai_handoff_t *handoff,
                  xiaotai_cloud_service_wechat_ref route, const char peer_id[65])
{
    if (handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
        args->has_opaque_ref = handoff->has_opaque_ref;
        args->opaque_ref = route;
        args->wechat_contact = handoff->wechat_contact;
    } else {
        memcpy(args->peer_id, peer_id, sizeof args->peer_id);
    }
}
#endif

#if XIAOTAI_FEATURE_AI_TALK && XIAOTAI_FEATURE_ROOM
void ai_room_args(ai_target_args_t *args, const live_ai_handoff_t *handoff, const char session_id[33])
{
    memcpy(args->room_code, handoff->room_code, sizeof args->room_code);
    memcpy(args->room_password, handoff->room_password, sizeof args->room_password);
    memcpy(args->room_session_id, session_id, sizeof args->room_session_id);
}
#endif

#if XIAOTAI_FEATURE_AI_TALK
void ai_resolve_tool(const ai_routes_t *routes, const xiaotai_cloud_ai_method *msg,
                     live_ai_handoff_t *handoff, ai_tool_reply_t *reply)
{
    if (routes->busy) {
        reply->err_status = "busy";
        reply->err_message = "设备当前正忙，无法执行语音控制";
    } else if (!routes->online) {
        reply->err_status = "offline";
        reply->err_message = "设备当前未在线";
    } else if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT) {
#if CORE_ANY_CALL
        ai_resolve_call(&routes->book, msg, handoff, reply);
#endif
    } else {
#if XIAOTAI_FEATURE_ROOM
        ai_resolve_room(msg, routes->room_supported, routes->online_gen, handoff, reply);
#endif
    }
#if !CORE_ANY_CALL && !XIAOTAI_FEATURE_ROOM
    (void)handoff;
#endif
}

void ai_tool_reply(const ai_tx_t *tx, const xiaotai_cloud_ai_message *msg, int32_t error_code,
                   const char *status, const char *message, const xiaotai_cloud_ai_sound *sound)
{
    xiaotai_err_t err = sound
        ? xiaotai_cloud_ai_sound_reply(msg, error_code, status, message, sound, tx->packet)
        : xiaotai_cloud_ai_tool_reply(msg, !error_code, error_code, status, message,
                                      XIAOTAI_CLOUD_AI_CHANNEL_AUTO, NULL, NULL, tx->packet);
    if (!err) err = ai_session_owner.enqueue(tx->item);
    if (err) XIAOTAI_LOGW(LIVE_TAG, "ai tool reply failed: err=%d", (int)err);
}

bool ai_handoff_reply(const xiaotai_cloud_ai_message *request, const ai_tool_reply_t *reply,
                      xiaotai_cloud_ai_packet *packet)
{
    if (!request || !request->u.method.reply_required) return true;
    return xiaotai_cloud_ai_tool_reply(request, true, 0, "ok", reply->message, reply->channel,
                                       reply->target_id[0] ? reply->target_id : NULL,
                                       reply->matched_name[0] ? reply->matched_name : NULL, packet) == XIAOTAI_OK;
}

void ai_handoff_scheduled(uint64_t biz, uint64_t rtc, live_ai_handoff_kind_t kind, xiaotai_err_t error)
{
    if (error) {
        XIAOTAI_LOGW(LIVE_TAG, "ai handoff enqueue failed: gen=%llu err=%d",
                     (unsigned long long)biz, (int)error);
        return;
    }
    /* A saturated owner FIFO must not leave a completed reply in ENDING. */
    ai_delivery_owner.arm();
    XIAOTAI_LOGI(LIVE_TAG, "ai handoff scheduled: gen=%llu rtc_gen=%llu kind=%d",
                 (unsigned long long)biz, (unsigned long long)rtc, (int)kind);
}
#endif
