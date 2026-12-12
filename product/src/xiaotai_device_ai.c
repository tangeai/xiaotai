#include "xiaotai_device_ai.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"

enum {
    AI_CONNECT_TIMEOUT_MS = 15000U,
    AI_END_ARRIVAL_GRACE_MS = 1500U,
    AI_END_DRAIN_TIMEOUT_MS = 5000U,
    AI_REMOTE_CLOSE_DRAIN_TIMEOUT_MS = 3000U,
};

static bool current(const xiaotai_device_ai_t *ai, uint32_t generation)
{
    return ai && ai->runtime &&
           ai->runtime->owner == XIAOTAI_OWNER_AI &&
           ai->runtime->generation == generation;
}

static bool audio_available(const xiaotai_device_ai_t *ai)
{
    return ai->capture_available && ai->playback_available;
}

static void reset_session_fields(xiaotai_device_ai_t *ai)
{
    xiaotai_ai_end_drain_cancel(&ai->end_drain);
    xiaotai_ai_view_init(&ai->view);
    ai->role_id[0] = '\0';
    ai->request_id[0] = '\0';
    ai->token_requested = false;
    ai->whip_requested = false;
    ai->transport_ready = false;
    ai->media_started = false;
    ai->remote_draining = false;
    ai->remote_drain_deadline_ms = 0U;
}

static void finish_now(xiaotai_device_ai_t *ai, uint32_t generation,
                       xiaotai_ai_end_reason_t reason, bool call_close)
{
    if (!current(ai, generation)) return;
    ai->last_end_reason = reason;
    xiaotai_ai_end_drain_cancel(&ai->end_drain);
    if (call_close && ai->port.close_ai) {
        ai->port.close_ai(ai->port.context, generation, true);
    }
    xiaotai_runtime_finish(ai->runtime, generation);
    reset_session_fields(ai);
}

void xiaotai_device_ai_init(xiaotai_device_ai_t *ai,
                            xiaotai_runtime_t *runtime,
                            const xiaotai_device_ai_port_t *port)
{
    if (!ai) return;
    memset(ai, 0, sizeof(*ai));
    ai->runtime = runtime;
    if (port) ai->port = *port;
    xiaotai_ai_view_init(&ai->view);
}

void xiaotai_device_ai_set_device_id(xiaotai_device_ai_t *ai,
                                     const char *device_id)
{
    if (!ai) return;
    if (!device_id || !*device_id) {
        ai->device_id[0] = '\0';
        return;
    }
    snprintf(ai->device_id, sizeof(ai->device_id), "%s", device_id);
}

void xiaotai_device_ai_online(xiaotai_device_ai_t *ai, bool online,
                              uint32_t now_ms)
{
    (void)now_ms;
    if (!ai) return;
    ai->online = online;
    if (!online && ai->runtime && ai->runtime->owner == XIAOTAI_OWNER_AI) {
        finish_now(ai, ai->runtime->generation, XIAOTAI_AI_END_OFFLINE, true);
    }
}

void xiaotai_device_ai_set_mic_muted(xiaotai_device_ai_t *ai, bool muted)
{
    if (!ai) return;
    ai->mic_muted = muted;
}

void xiaotai_device_ai_audio(xiaotai_device_ai_t *ai, bool capture,
                             bool playback, uint32_t now_ms)
{
    (void)now_ms;
    if (!ai) return;
    ai->capture_available = capture;
    ai->playback_available = playback;
    if (!audio_available(ai) && ai->runtime &&
        ai->runtime->owner == XIAOTAI_OWNER_AI) {
        finish_now(ai, ai->runtime->generation,
                   XIAOTAI_AI_END_MEDIA_UNAVAILABLE, true);
    }
}

xiaotai_ai_reject_t xiaotai_device_ai_start(xiaotai_device_ai_t *ai,
                                            uint32_t now_ms)
{
    if (!ai || !ai->runtime) return XIAOTAI_AI_REJECT_PORT_FAILED;
    if (ai->mic_muted) {
        ai->last_reject = XIAOTAI_AI_REJECT_MIC_MUTED;
        return ai->last_reject;
    }
    if (!ai->online) {
        ai->last_reject = XIAOTAI_AI_REJECT_OFFLINE;
        return ai->last_reject;
    }
    if (!audio_available(ai)) {
        ai->last_reject = XIAOTAI_AI_REJECT_NO_AUDIO;
        return ai->last_reject;
    }
    if (ai->runtime->owner != XIAOTAI_OWNER_NONE ||
        xiaotai_runtime_has_incoming(ai->runtime)) {
        ai->last_reject = XIAOTAI_AI_REJECT_BUSY;
        return ai->last_reject;
    }
    if (!ai->port.request_token || !ai->port.connect_whip ||
        !ai->port.prepare_media || !ai->port.send_command ||
        !ai->port.start_uplink || !ai->port.close_ai) {
        ai->last_reject = XIAOTAI_AI_REJECT_PORT_FAILED;
        return ai->last_reject;
    }
    if (!xiaotai_runtime_begin(ai->runtime, XIAOTAI_OWNER_AI, false)) {
        ai->last_reject = XIAOTAI_AI_REJECT_BUSY;
        return ai->last_reject;
    }
    const uint32_t generation = ai->runtime->generation;
    reset_session_fields(ai);
    ai->last_reject = XIAOTAI_AI_REJECT_NONE;
    ai->last_end_reason = XIAOTAI_AI_END_REASON_NONE;
    ai->token_requested = true;
    xiaotai_runtime_arm_timeout(ai->runtime, generation, now_ms,
                                AI_CONNECT_TIMEOUT_MS);
    if (!ai->port.request_token(ai->port.context, generation)) {
        ai->last_reject = XIAOTAI_AI_REJECT_PORT_FAILED;
        finish_now(ai, generation, XIAOTAI_AI_END_REMOTE_ERROR, true);
        return ai->last_reject;
    }
    return XIAOTAI_AI_REJECT_NONE;
}

void xiaotai_device_ai_token(xiaotai_device_ai_t *ai, uint32_t generation,
                             const char *peer_id, const char *token,
                             const char *role_id, uint32_t now_ms)
{
    if (!current(ai, generation) ||
        ai->runtime->state != XIAOTAI_STATE_AI_CONNECTING ||
        ai->whip_requested) {
        return;
    }
    ai->whip_requested = true;
    if (!peer_id || !*peer_id || !token || !*token) {
        finish_now(ai, generation, XIAOTAI_AI_END_REMOTE_ERROR, true);
        return;
    }
    snprintf(ai->role_id, sizeof(ai->role_id), "%s",
             (role_id && *role_id) ? role_id : "default");
    xiaotai_runtime_arm_timeout(ai->runtime, generation, now_ms,
                                AI_CONNECT_TIMEOUT_MS);
    if (!ai->port.connect_whip(ai->port.context, generation, peer_id, token)) {
        finish_now(ai, generation, XIAOTAI_AI_END_REMOTE_ERROR, true);
    }
}

void xiaotai_device_ai_connected(xiaotai_device_ai_t *ai, uint32_t generation,
                                 bool ok, uint32_t now_ms)
{
    if (!current(ai, generation) ||
        ai->runtime->state != XIAOTAI_STATE_AI_CONNECTING ||
        ai->transport_ready) {
        return;
    }
    if (!ok || !audio_available(ai)) {
        finish_now(ai, generation,
                   ok ? XIAOTAI_AI_END_MEDIA_UNAVAILABLE : XIAOTAI_AI_END_REMOTE_ERROR,
                   true);
        return;
    }
    if (!ai->port.prepare_media(ai->port.context, generation)) {
        finish_now(ai, generation, XIAOTAI_AI_END_MEDIA_UNAVAILABLE, true);
        return;
    }
    if (!xiaotai_runtime_connected(ai->runtime, generation)) {
        finish_now(ai, generation, XIAOTAI_AI_END_REMOTE_ERROR, true);
        return;
    }
    ai->transport_ready = true;
    snprintf(ai->request_id, sizeof(ai->request_id), "%08x%08x",
             (unsigned)generation, (unsigned)now_ms);
    char payload[512];
    const char *device_id = ai->device_id[0] ? ai->device_id : "xiaotai-desktop";
    const char *role_id = ai->role_id[0] ? ai->role_id : "default";
    const int length = xiaotai_ai_encode_start(payload, sizeof(payload),
                                               ai->request_id, device_id,
                                               role_id);
    if (length <= 0 ||
        !ai->port.send_command(ai->port.context, generation, payload,
                               (size_t)length)) {
        finish_now(ai, generation, XIAOTAI_AI_END_REMOTE_ERROR, true);
        return;
    }
    xiaotai_runtime_arm_timeout(ai->runtime, generation, now_ms,
                                AI_CONNECT_TIMEOUT_MS);
}

static void inspect_round_boundary(xiaotai_device_ai_t *ai, uint32_t generation,
                                   const char *json, size_t length)
{
    cJSON *root = cJSON_ParseWithLength(json, length);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return;
    }
    const cJSON *method = cJSON_GetObjectItemCaseSensitive(root, "method");
    if (cJSON_IsString(method) && method->valuestring) {
        if (strcmp(method->valuestring, "round_start") == 0) {
            if (ai->port.set_playback_end)
                ai->port.set_playback_end(ai->port.context, generation, false);
            if (ai->port.begin_round)
                ai->port.begin_round(ai->port.context, generation);
        } else if (strcmp(method->valuestring, "round_end") == 0) {
            if (ai->port.set_playback_end)
                ai->port.set_playback_end(ai->port.context, generation, true);
        }
    }
    cJSON_Delete(root);
}

void xiaotai_device_ai_command(xiaotai_device_ai_t *ai, uint32_t generation,
                               const char *json, size_t length,
                               const xiaotai_contacts_t *contacts,
                               uint32_t now_ms)
{
    if (!current(ai, generation) || !json || length == 0U ||
        ai->remote_draining) {
        return;
    }
    const xiaotai_ai_message_t message =
        xiaotai_ai_decode_message(json, length, ai->request_id);
    switch (message) {
    case XIAOTAI_AI_MESSAGE_START_ACCEPTED:
        if (ai->runtime->state != XIAOTAI_STATE_AI_CONNECTING ||
            !ai->transport_ready) {
            return;
        }
        if (!audio_available(ai) ||
            !ai->port.start_uplink(ai->port.context, generation)) {
            finish_now(ai, generation, XIAOTAI_AI_END_MEDIA_UNAVAILABLE, true);
            return;
        }
        ai->media_started = true;
        xiaotai_runtime_media_started(ai->runtime, generation);
        break;
    case XIAOTAI_AI_MESSAGE_START_REJECTED:
        finish_now(ai, generation, XIAOTAI_AI_END_REJECTED, true);
        break;
    case XIAOTAI_AI_MESSAGE_UI: {
        char copy[1024];
        const size_t n = length < sizeof(copy) - 1U ? length : sizeof(copy) - 1U;
        memcpy(copy, json, n);
        copy[n] = '\0';
        (void)xiaotai_ai_view_apply(&ai->view, copy, now_ms);
        inspect_round_boundary(ai, generation, json, length);
        break;
    }
    case XIAOTAI_AI_MESSAGE_END:
        if (ai->port.stop_uplink)
            ai->port.stop_uplink(ai->port.context, generation);
        if (ai->port.set_playback_end)
            ai->port.set_playback_end(ai->port.context, generation, true);
        xiaotai_ai_end_drain_begin(&ai->end_drain, generation, now_ms,
                                   AI_END_ARRIVAL_GRACE_MS,
                                   AI_END_DRAIN_TIMEOUT_MS);
        break;
    case XIAOTAI_AI_MESSAGE_CALL_INTENT: {
        char copy[1024];
        if (length >= sizeof(copy) || memchr(json, 0, length)) break;
        memcpy(copy, json, length);
        copy[length] = 0;
        const char *end = NULL;
        cJSON *request = cJSON_ParseWithOpts(copy, &end, true);
        if (!request) break;
        cJSON_Delete(request);
        xiaotai_contact_t matched;
        bool wechat_video = false;
        const xiaotai_contact_match_t match = contacts ?
            xiaotai_contacts_resolve_call_media_json(contacts, copy, &matched,
                                                     &wechat_video) :
            XIAOTAI_CONTACT_MATCH_NOT_FOUND;
        const bool found = match == XIAOTAI_CONTACT_MATCH_OK;
        const bool ok = found && ai->runtime->state == XIAOTAI_STATE_AI_ACTIVE &&
            !ai->end_drain.pending && !ai->remote_draining && !ai->mic_muted &&
            !xiaotai_runtime_has_incoming(ai->runtime) && ai->port.can_dial && ai->port.dial &&
            (matched.type == XIAOTAI_CONTACT_VOIP || matched.online) &&
            ai->port.can_dial(ai->port.context, &matched);
        char response[512];
        const bool ambiguous = match == XIAOTAI_CONTACT_MATCH_AMBIGUOUS;
        const char *status = ok ? "accepted" : ambiguous ? "ambiguous" :
                             found ? "unavailable" : "not_found";
        const char *detail = ok ? "正在呼叫" : ambiguous ? "存在多个同名联系人" :
                             found ? "当前无法呼叫" : "未找到联系人";
        const int rlen = xiaotai_ai_encode_call_action_result(
            response, sizeof(response), copy, ok, status, detail,
            ok ? (matched.type == XIAOTAI_CONTACT_VOIP ? "wechat" : "device") : NULL,
            ok ? matched.id : NULL, found ? matched.name : NULL);
        if (rlen < 0 || (rlen > 0 && (!ai->port.send_command ||
            !ai->port.send_command(ai->port.context, generation, response, (size_t)rlen)))) break;
        if (ok) {
            finish_now(ai, generation, XIAOTAI_AI_END_LOCAL, true);
            ai->port.dial(ai->port.context, &matched, wechat_video, now_ms);
        }
        break;
    }
    case XIAOTAI_AI_MESSAGE_IGNORE:
    case XIAOTAI_AI_MESSAGE_INVALID:
    default:
        break;
    }
}

void xiaotai_device_ai_stop(xiaotai_device_ai_t *ai, uint32_t generation,
                            uint32_t now_ms)
{
    (void)now_ms;
    if (!current(ai, generation)) return;
    if (ai->transport_ready && !ai->remote_draining && ai->port.send_command) {
        static const char end_json[] =
            "{\"jsonrpc\":\"2.0\",\"method\":\"end_session\"}";
        (void)ai->port.send_command(ai->port.context, generation, end_json,
                                    sizeof(end_json) - 1U);
    }
    finish_now(ai, generation, XIAOTAI_AI_END_LOCAL, true);
}

void xiaotai_device_ai_closed(xiaotai_device_ai_t *ai, uint32_t generation,
                              bool error, uint32_t now_ms)
{
    if (!current(ai, generation)) return;
    const bool normal = xiaotai_ai_remote_close_is_normal(
        &ai->end_drain, generation, ai->media_started);
    const xiaotai_ai_end_reason_t reason =
        (normal && !error) ? XIAOTAI_AI_END_REMOTE_NORMAL :
        normal ? XIAOTAI_AI_END_REMOTE_NORMAL : XIAOTAI_AI_END_REMOTE_ERROR;
    if (ai->port.stop_uplink)
        ai->port.stop_uplink(ai->port.context, generation);
    if (ai->port.set_playback_end)
        ai->port.set_playback_end(ai->port.context, generation, true);
    const bool drained = !ai->port.playback_drained ||
                         ai->port.playback_drained(ai->port.context, generation);
    if ((ai->media_started || ai->end_drain.accepted) && !drained &&
        !ai->remote_draining) {
        xiaotai_ai_end_drain_cancel(&ai->end_drain);
        ai->remote_draining = true;
        ai->remote_drain_deadline_ms = now_ms + AI_REMOTE_CLOSE_DRAIN_TIMEOUT_MS;
        ai->last_end_reason = reason;
        return;
    }
    finish_now(ai, generation, reason, true);
}

void xiaotai_device_ai_tick(xiaotai_device_ai_t *ai, uint32_t now_ms)
{
    if (!ai || !ai->runtime || ai->runtime->owner != XIAOTAI_OWNER_AI) return;
    const uint32_t generation = ai->runtime->generation;
    const bool drained = !ai->port.playback_drained ||
                         ai->port.playback_drained(ai->port.context, generation);
    if (ai->remote_draining) {
        const bool timed_out =
            (int32_t)(now_ms - ai->remote_drain_deadline_ms) >= 0;
        if (drained || timed_out) {
            const xiaotai_ai_end_reason_t reason =
                ai->last_end_reason != XIAOTAI_AI_END_REASON_NONE ?
                    ai->last_end_reason : XIAOTAI_AI_END_REMOTE_NORMAL;
            finish_now(ai, generation, reason, true);
        }
        return;
    }
    if (ai->end_drain.pending) {
        const xiaotai_ai_end_drain_result_t step = xiaotai_ai_end_drain_step(
            &ai->end_drain, generation, now_ms, drained);
        if (step == XIAOTAI_AI_END_DRAIN_DISCONNECT) {
            if (ai->port.close_ai) {
                ai->port.close_ai(ai->port.context, generation, false);
            }
        }
        return;
    }
    if (ai->runtime->deadline_ms &&
        (int32_t)(now_ms - ai->runtime->deadline_ms) >= 0) {
        finish_now(ai, generation, XIAOTAI_AI_END_TIMEOUT, true);
    }
}
