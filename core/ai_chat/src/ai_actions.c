// SPDX-License-Identifier: MIT
#include "../../internal/ai_domain.h"

#include <string.h>

#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"

#define LIVE_TAG "live_session"

#if XIAOTAI_FEATURE_AI_TALK
/* A cut after remote end finishes the pending close without another command. */
void ai_interrupt(const ai_session_ops_t *owner, const ai_tx_t *tx, const xiaotai_live_media_ops_t *media, bool ending)
{
    if (media->flush_playback) (void)media->flush_playback(tx->rtc);
    if (ending) {
        owner->teardown();
        return;
    }
    if (!owner->cut(tx->rtc)) return;
    const xiaotai_err_t err = tx->can_send && tx->packet->size
        ? owner->enqueue(tx->item) : XIAOTAI_ERR_INVALID_STATE;
    if (err) live_sess_fail_ai_session_owner(tx->biz, tx->rtc, "interrupt", err, true, XIAOTAI_UI_AI_START_ERROR_OTHER);
}

void ai_submit_speech(const ai_session_ops_t *owner, const ai_tx_t *tx)
{
    if (!tx->rtc || !tx->can_send) return;
    xiaotai_err_t err = xiaotai_cloud_ai_submit(tx->packet);
    if (!err) err = owner->enqueue(tx->item);
    if (err)
        XIAOTAI_LOGW(LIVE_TAG, "ai submit_speech enqueue failed: gen=%llu err=%d",
                     (unsigned long long)tx->biz, (int)err);
}

void ai_stop(const ai_tx_t *tx)
{
    XIAOTAI_LOGI(LIVE_TAG, "ai stop: gen=%llu rtc_gen=%llu", (unsigned long long)tx->biz,
                 (unsigned long long)tx->rtc);
    if (!tx->can_send) {
        ai_session_owner.teardown();
        return;
    }
    const bool hold = ai_session_owner.prepare_end(tx->rtc);
    const bool queued = xiaotai_cloud_ai_end(tx->packet) == XIAOTAI_OK &&
                        ai_session_owner.enqueue(tx->item) == XIAOTAI_OK;
    ai_session_owner.finish_end(tx->rtc, queued, hold);
}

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
static uint32_t ai_voice_intent(const char *name, bool exact)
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

static bool ai_voice_tool_allowed(const xiaotai_cloud_ai_method *msg, const xiaotai_voice_policy_t *p)
{
    if (p->enabled_mode == XIAOTAI_POLICY_DISABLED || msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_FORBIDDEN)
        return false;
    uint32_t intents = 0;
    if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_CALL_CONTACT) intents |= XIAOTAI_VOICE_INTENT_CALL_CONTACT;
    if (msg->tool_kind == XIAOTAI_CLOUD_AI_TOOL_JOIN_ROOM) intents |= XIAOTAI_VOICE_INTENT_ROOM_JOIN;
    for (size_t i = 0; i < msg->action_count; ++i) intents |= ai_voice_intent(msg->actions[i], false);
    const uint32_t safe = XIAOTAI_VOICE_INTENT_CALL_CONTACT | XIAOTAI_VOICE_INTENT_ROOM_JOIN |
                          XIAOTAI_VOICE_INTENT_VOLUME | XIAOTAI_VOICE_INTENT_AI_TALK;
    return !(intents & p->forbidden_intents_mask) && !(intents & ~(safe | p->allowed_intents_mask));
}

static bool ai_forward_skill(const xiaotai_cloud_ai_method *msg, const xiaotai_voice_policy_t *p)
{
    if (!p->custom_skills_passthrough ||
        msg->action_count != 1 || ai_voice_intent(msg->actions[0], false)) return false;
    xiaotai_args_t args = {0};
    const size_t size = strlen(msg->actions[0]);
    if (!size || size >= sizeof args.text) return false;
    memcpy(args.text, msg->actions[0], size + 1);
    return !xiaotai_event_emit("product.custom_skill", &args, msg->raw_params_json, msg->raw_params_size);
}

bool ai_set_output(const xiaotai_live_media_ops_t *media, xiaotai_cloud_ai_sound *sound)
{
    /* Preserve the other control from the device, even if the UI is stale.
     * Publish and save only the effective pair after a successful readback. */
    unsigned volume;
    bool muted;
    if (!media->get_output || !media->set_output ||
        media->get_output(&volume, &muted) != XIAOTAI_MEDIA_OK || volume > 100U) return false;
    if (sound->has_volume) volume = sound->volume;
    if (sound->has_muted) muted = sound->muted;
    if (media->set_output(volume, muted) != XIAOTAI_MEDIA_OK ||
        media->get_output(&volume, &muted) != XIAOTAI_MEDIA_OK || volume > 100U) return false;

    *sound = (xiaotai_cloud_ai_sound){.has_volume = true, .volume = volume, .has_muted = true, .muted = muted};
    return true;
}

static bool handle_sound(const ai_command_ops_t *owner, uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *request)
{
    xiaotai_cloud_ai_sound sound;
    const xiaotai_cloud_ai_sound_status status = xiaotai_cloud_ai_sound_args(request, &sound);
    if (status == XIAOTAI_CLOUD_AI_SOUND_NONE) return false;
    if (status != XIAOTAI_CLOUD_AI_SOUND_VALID)
        owner->reply(biz_gen, rtc_gen, request, -32602, "invalid_params", "声音参数无效", &sound);
    else if (!owner->sound(biz_gen, rtc_gen, &sound))
        owner->reply(biz_gen, rtc_gen, request, -32012, "failed", "声音设置失败", &sound);
    else
        owner->reply(biz_gen, rtc_gen, request, 0, "ok", "声音已设置", &sound);
    return true;
}

static void handle_tool(const ai_command_ops_t *owner, const xiaotai_voice_policy_t *policy,
                        uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_cloud_ai_message *request)
{
    const xiaotai_cloud_ai_method *msg = &request->u.method;
    if (!ai_voice_tool_allowed(msg, policy)) {
        XIAOTAI_LOGW(LIVE_TAG, "ai tool forbidden rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        owner->error(biz_gen, rtc_gen, request, -32003, "forbidden", "该操作不允许通过语音控制");
        return;
    }
    switch (msg->tool_kind) {
    case XIAOTAI_CLOUD_AI_TOOL_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool invalid params rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        owner->error(biz_gen, rtc_gen, request, -32602, "invalid_params", "语音指令参数无效");
        return;
    case XIAOTAI_CLOUD_AI_TOOL_ACTION:
        /* Keep sound handling outside the large handoff stack frame. */
        if (handle_sound(owner, biz_gen, rtc_gen, request)) return;
        if (ai_forward_skill(msg, policy)) {
            owner->reply(biz_gen, rtc_gen, request, 0, "queued", "已提交", NULL);
            return;
        }
        /* fall through */
    case XIAOTAI_CLOUD_AI_TOOL_UNKNOWN:
        owner->error(biz_gen, rtc_gen, request, -32601, "unsupported", "不支持的设备动作");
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
        owner->error(biz_gen, rtc_gen, request, -32601, "unsupported", "不支持的设备动作");
        return;
    }
    owner->handoff(biz_gen, rtc_gen, request);
}

void ai_receive(const ai_command_ops_t *owner, const ai_rx_t *rx, const xiaotai_voice_policy_t *policy,
                const xiaotai_cloud_service_rtc_command_event *ev, xiaotai_cloud_ai_scratch_t *scratch,
                xiaotai_cloud_ai_message *msg, xiaotai_cloud_ai_packet *turn)
{
    const uint64_t biz_gen = rx->biz;
    const bool handshake_acked = rx->acknowledged;
    const size_t size = ev->size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX
                            ? (size_t)ev->size
                            : (size_t)XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX;
    (void)xiaotai_cloud_ai_read((const char *)ev->data, size, handshake_acked ? NULL : rx->request_id,
                                LIVE_AI_AUDIO_MODE, scratch, msg,
                                handshake_acked ? NULL : turn);
    if (rx->talking) {
#if CORE_ANY_CALL
        const xiaotai_cloud_ai_method *method = &msg->u.method;
        if (msg->kind == XIAOTAI_CLOUD_AI_METHOD && method->tool_kind == XIAOTAI_CLOUD_AI_TOOL_ACTION &&
            method->action_count == 1 && ai_voice_tool_allowed(method, policy) &&
            ai_voice_intent(method->actions[0], true) == XIAOTAI_VOICE_INTENT_CALL_HANGUP)
            owner->hangup(biz_gen);
#endif
        goto cleanup;
    }
    if (rx->handing_off && (msg->kind == XIAOTAI_CLOUD_AI_ROUND_START ||
                            msg->kind == XIAOTAI_CLOUD_AI_ROUND_END ||
                            msg->kind == XIAOTAI_CLOUD_AI_INTERRUPT)) goto cleanup;

    switch (msg->kind) {
    case XIAOTAI_CLOUD_AI_ACCEPTED:
        if (rx->sent && !handshake_acked) owner->accept(biz_gen, ev->generation, turn);
        break;
    case XIAOTAI_CLOUD_AI_REFUSED:
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_refused",
                                        XIAOTAI_ERR_INVALID_RESPONSE, true, XIAOTAI_UI_AI_START_ERROR_CONNECT);
        break;
    case XIAOTAI_CLOUD_AI_UNSUPPORTED:
        live_sess_fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported_audio",
                                        XIAOTAI_ERR_NOT_SUPPORTED, true, XIAOTAI_UI_AI_START_ERROR_MEDIA);
        break;
    case XIAOTAI_CLOUD_AI_CAPTION:
        if (handshake_acked) owner->caption(biz_gen, ev->generation, &msg->u.caption);
        break;
    case XIAOTAI_CLOUD_AI_ROUND_START:
        if (handshake_acked) owner->begin(biz_gen, ev->generation);
        break;
    case XIAOTAI_CLOUD_AI_ROUND_END:
    case XIAOTAI_CLOUD_AI_INTERRUPT:
        if (handshake_acked)
            owner->finish(biz_gen, ev->generation, msg->kind == XIAOTAI_CLOUD_AI_INTERRUPT);
        break;
    case XIAOTAI_CLOUD_AI_END:
        if (!handshake_acked) {
            live_sess_fail_ai_session_owner(biz_gen, ev->generation, "early_end", XIAOTAI_ERR_INVALID_RESPONSE,
                                            true, XIAOTAI_UI_AI_START_ERROR_CONNECT);
            break;
        }
        XIAOTAI_LOGI(LIVE_TAG, "ai remote end_session: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                     (unsigned long long)ev->generation);
        if (owner->drain(ev->generation)) break;
        ai_session_owner.teardown();
        break;
    case XIAOTAI_CLOUD_AI_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai invalid command: gen=%llu rtc_gen=%llu size=%u",
                     (unsigned long long)biz_gen, (unsigned long long)ev->generation, (unsigned)size);
        break;
    case XIAOTAI_CLOUD_AI_METHOD:
        if (handshake_acked) handle_tool(owner, policy, biz_gen, ev->generation, msg);
        break;
    case XIAOTAI_CLOUD_AI_OTHER_REPLY:
    default:
        break;
    }
cleanup:
    if (!handshake_acked) xiaotai_live_wipe(turn, sizeof *turn);
    xiaotai_live_wipe(msg, sizeof *msg);
    xiaotai_live_wipe(scratch, sizeof *scratch);
}
#endif

static const char *caption_emotion(const char *word)
{
    static const struct { const char *tag, *alias; } emotions[] = {
        {"neutral", "中性"}, {"happy", "开心"}, {"laughing", "兴奋"}, {"relaxed", "温和"},
        {"loving", "安慰"}, {"thinking", "思考"}, {"surprised", "惊讶"}, {"confident", "严肃"},
        {"sleepy", "困倦"}, {"confused", "困惑"}, {"funny", NULL}, {"sad", NULL},
        {"angry", NULL}, {"crying", NULL}, {"embarrassed", NULL}, {"shocked", NULL},
        {"winking", NULL}, {"cool", NULL}, {"delicious", NULL}, {"kissy", NULL}, {"silly", NULL},
    };
    if (!word || !word[0]) return NULL;
    for (size_t i = 0; i < sizeof emotions / sizeof emotions[0]; ++i) {
        if (!strcmp(word, emotions[i].tag) || (emotions[i].alias && !strcmp(word, emotions[i].alias)))
            return emotions[i].tag;
    }
    return NULL;
}

bool ai_append_caption(ai_caption_t *line, const xiaotai_cloud_ai_caption *msg)
{
    const uint8_t speaker = msg->from_ai ? XIAOTAI_UI_SPEAKER_ASSISTANT : XIAOTAI_UI_SPEAKER_USER;
    const char *tag = msg->from_ai ? caption_emotion(msg->emotion) : NULL;
    if (!msg->text[0] && !msg->truncated && !tag) {
        if (msg->final && speaker == line->speaker) line->open = line->cut = false;
        return false;
    }
    /* A new speaker may start before the previous segment's final marker. */
    if (speaker != line->speaker) {
        line->open = line->cut = false;
        line->speaker = speaker;
        line->duration_ms = 0U;
    }
    /* An unfinished replacement shares the sentence's emotion, not its text. */
    if (!line->open) line->emotion[0] = '\0';
    if (!line->open || !msg->pieces) {
        line->text[0] = '\0';
        line->cut = false;
    }
    line->open = !msg->final;
    const bool changed = tag && strcmp(tag, line->emotion);
    if (changed) line->copy(line->emotion, line->emotion_size, tag);

    /* After the first missing character no later fragment is a safe prefix. */
    const bool ignored = line->cut && !changed;
    if (msg->truncated) line->cut = true;
    if (!line->cut && msg->text[0]) {
        const size_t used = strlen(line->text);
        const size_t room = line->text_size - used;
        line->copy(line->text + used, room, msg->text);
        line->cut = strlen(msg->text) >= room;
    }
    if (msg->final) line->open = line->cut = false;
    return !ignored;
}
