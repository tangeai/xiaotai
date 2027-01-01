// SPDX-License-Identifier: MIT
#include "cloud_notice_internal.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/clock.h"

#if CLOUD_CONTACTS
/* Keep the offer in peer order. Camera flags and the original dial intent
 * can only narrow it. The business layer still matches local codecs. */
uint8_t cloud_notice_video(const xiaotai_json_doc_t *doc, int obj, bool video, xiaotai_cloud_service_peer_video *peer,
                            xiaotai_cloud_service_voip_signal *wx, const Signals *state)
{
    xiaotai_json_view_t view;
    size_t len;
    const char *raw = xiaotai_json_raw(doc, obj, &len);
    if (!raw || xiaotai_json_view_parse(raw, len, NULL, &view)) return CLOUD(VOIP_AUDIO);
    *peer = peer_profile(view, wx != NULL);
    if (!video) return CLOUD(VOIP_AUDIO);
    bool send = xiaotai_cloud_service_video_bits(peer->down_video) != 0;
    bool receive = xiaotai_cloud_service_video_bits(peer->up_video) != 0;
#if XIAOTAI_FEATURE_WECHAT
    if (wx) {
        bool outgoing = wx->attempt != 0;
        uint8_t requested = state->outgoing.video_dir;
        if (!outgoing && peer_offer_absent(view)) {
            wx->bridge_up = state->bridge_up;
            wx->bridge_down = state->bridge_down;
            send = wx->bridge_up == CLOUD(CODEC_H264) || wx->bridge_up == CLOUD(CODEC_MJPEG);
            receive = wx->bridge_down == CLOUD(CODEC_MJPEG);
        }
        bool caller = camera_allowed(view, "wx_caller_camera_status");
        bool listener = camera_allowed(view, "wx_listener_camera_status");
        send &= outgoing ? caller && sends_video(requested) : listener;
        receive &= outgoing ? listener && receives_video(requested) : caller;
    }
#else
    (void)state;
#endif
    if (send) return receive ? CLOUD(VOIP_SENDRECV) : CLOUD(VOIP_SENDONLY);
    return receive ? CLOUD(VOIP_RECVONLY) : CLOUD(VOIP_AUDIO);
}
#endif

#if XIAOTAI_FEATURE_ROOM
static xiaotai_err_t room_notice(Session *s, const xiaotai_json_doc_t *doc, bool close)
{
    xiaotai_cloud_service_room_signal event = {.online_generation = online_generation(s),
                                               .kind = close ? CLOUD(ROOM_CLOSED) : CLOUD(ROOM_ASSIGNMENT_CHANGED)};
    if (xiaotai_json_int(doc, member(doc, 0, "assignment_version"), &event.assignment_version) ||
        event.assignment_version < 0 || event.assignment_version > INT64_C(9007199254740991) ||
        !signal_field(doc, 0, "room_id", event.room_id, sizeof event.room_id))
        return XIAOTAI_OK;
    if (!close) {
        char request[65] = {0}, ack[512];
        int64_t expires;
        if (!signal_field(doc, 0, "request_id", request, sizeof request) || !*request ||
            xiaotai_json_int(doc, member(doc, 0, "expires_at"), &expires) || expires <= 0 ||
            (xiaotai_clock_synced() && expires <= xiaotai_clock_unix_ms() / 1000))
            return XIAOTAI_OK;
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, ack, sizeof ack);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "request_id", request);
        xiaotai_json_put_bool(&w, "ack", true);
        xiaotai_json_object_end(&w);
        size_t size;
        if (xiaotai_json_writer_end(&w, &size) || xiaotai_presence_publish(s->online, ack, size)) return XIAOTAI_FAIL;
    }
    if (!signal_try_lock(s)) return XIAOTAI_FAIL;
    Signals *state = &s->data->signals;
    xiaotai_err_t e = XIAOTAI_OK;
    bool current = close ? *event.room_id && !strcmp(event.room_id, state->room.id) &&
                               event.assignment_version >= state->room.version &&
                               event.assignment_version >= state->version
                         : !state->version_known || event.assignment_version > state->version;
    if (current && atomic_load(&s->receiving)) {
        e = xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_ROOM_SIGNAL, NULL, &event, sizeof event);
        if (!e) {
            state->version_known = true;
            state->version = event.assignment_version;
            if (close) {
                strcpy(state->closed_room, event.room_id);
                state->room = (xiaotai_cloud_service_room){.version = event.assignment_version};
                xiaotai_signal_give(&s->tick);
            }
        }
    }
    signal_unlock(s);
    return e;
}
#endif

static bool wechat(const char *channel)
{
    return !strcmp(channel, "wx") || !strcmp(channel, "wechat") || !strcmp(channel, "voip");
}

#if CLOUD_CONTACTS
static xiaotai_err_t emit_contacts(uint64_t generation, xiaotai_cloud_service_contacts_scope scope)
{
    const xiaotai_cloud_service_contacts_updated update = {.online_generation = generation, .scope = scope};
    return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CONTACTS_UPDATED, NULL, &update, sizeof update);
}
#endif

xiaotai_err_t cloud_signal(void *ctx, presence_source_t source, const char *data, size_t size)
{
    Session *s = ctx;
    if (!atomic_load(&s->receiving))
        return XIAOTAI_OK;
#if CLOUD_CONTACTS
    xiaotai_cloud_service_call_signal event = {.online_generation = online_generation(s)};
    if (source == PRESENCE_CONTACTS_RETRY)
        return emit_contacts(event.online_generation, CLOUD(CONTACTS_ALL));
#endif
    xiaotai_json_token_t tokens[128];
    xiaotai_json_doc_t doc;
    size_t count;
    if (xiaotai_json_parse(data, size, tokens, 128, &count, &doc) || tokens[0].type != XIAOTAI_JSON_OBJECT)
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
    int payload = member(&doc, 0, "payload");
    char channel[32] = {0}, nested[32] = {0};
    if (payload == -2 || !signal_field(&doc, 0, "channel", channel, sizeof channel) ||
        (payload >= 0 && !signal_field(&doc, payload, "channel", nested, sizeof nested)))
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
    char type[32] = {0};
    if (!signal_field(&doc, 0, "type", type, sizeof type))
        return size > XIAOTAI_PRESENCE_FRAME_MAX ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_OK;
#if CLOUD_CONTACTS
    if (!strcmp(type, "callers_update")) {
        if (source != PRESENCE_NOTIFY || !event.online_generation || !atomic_load(&s->receiving))
            return XIAOTAI_OK;
        xiaotai_cloud_service_contacts_scope scope = CLOUD(CONTACTS_ALL);
        /* A delta is only a refresh hint. Never merge unversioned capabilities into a live book. */
        if (!*channel && payload >= 0) optional_field(&doc, payload, "contact_type", channel, sizeof channel);
#if !XIAOTAI_FEATURE_WECHAT
        if (wechat(channel) || wechat(nested)) return XIAOTAI_OK;
#endif
        if (presence_coalesce_contacts(s->online)) return XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT
        if (wechat(channel)) scope = CLOUD(CONTACTS_WECHAT);
#endif
        if (!strcmp(channel, "device")) scope = CLOUD(CONTACTS_DEVICE);
        xiaotai_err_t e = emit_contacts(event.online_generation, scope);
        if (e) presence_defer_contacts(s->online);
        return e;
    }
#endif
    bool wx = wechat(channel) || wechat(nested);
#if !XIAOTAI_FEATURE_WECHAT
    if (wx) return XIAOTAI_OK;
#endif
    if (wx && source == PRESENCE_RETAINED_CMD)
        return XIAOTAI_OK;
    if (!wx && size > XIAOTAI_PRESENCE_FRAME_MAX)
        return XIAOTAI_ERR_NOT_FOUND;
#if XIAOTAI_FEATURE_ROOM
    if (!strcmp(type, "room_assignment_changed") || !strcmp(type, "room_closed"))
        return room_notice(s, &doc, !strcmp(type, "room_closed"));
#endif
    if (!wx && source == PRESENCE_NOTIFY && strcmp(type, "callee_answered") &&
        strcmp(type, "call_reject") && strcmp(type, "call_cancel") && strcmp(type, "room_cancel"))
        return XIAOTAI_OK;
    /* Preserve the independent protocol envelope, never forward a call signal as raw JSON. */
    if (wx && (!*type || !strcmp(type, "device.profile") || !strcmp(type, "ai.caption") || !strncmp(type, "call.", 5)))
        return XIAOTAI_OK;
    if ((payload == -1 && member(&doc, 0, "type") == -1) ||
        !strcmp(type, "device.profile") || !strcmp(type, "ai.caption") ||
        !strcmp(type, "call.incoming") || !strcmp(type, "call.accept") || !strcmp(type, "call.reject") ||
        !strcmp(type, "call.hangup"))
        return XIAOTAI_ERR_NOT_FOUND;
#if CLOUD_CONTACTS
    static const char *const names[] = {"call_incoming", "callee_answered", "call_cancel",
                                         "call_reject", "room_cancel"};
    for (unsigned i = 0; i < sizeof names / sizeof *names; i++) {
        if (strcmp(type, names[i]))
            continue;
#if XIAOTAI_FEATURE_WECHAT
        if (wx) return payload >= 0 ? cloud_notice_wechat(s, &doc, payload, i, data, size) : XIAOTAI_OK;
#endif
#if CLOUD_DEVICE_CALL
        char mode[16] = {0};
        if (payload < 0 || !signal_field(&doc, payload, "call_type", mode, sizeof mode)) break;
        event.video = !strcmp(mode, "video");
        event.video_dir = cloud_notice_video(&doc, payload, event.video, &event.peer_video, NULL, NULL);
        event.kind = (xiaotai_cloud_service_signal_kind)i;
        if (payload < 0 || tokens[payload].type != XIAOTAI_JSON_OBJECT ||
            !signal_field(&doc, payload, "room_id", event.room_id, sizeof event.room_id) ||
            !signal_field(&doc, payload, "caller_id", event.caller_id, sizeof event.caller_id) ||
            !event.room_id[0] || (!event.caller_id[0] && event.kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) ||
            !atomic_load(&s->receiving))
            break;
        return xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_CALL_SIGNAL, NULL, &event, sizeof event)
                   ? XIAOTAI_FAIL : XIAOTAI_OK;
#endif
    }
#endif
    return XIAOTAI_OK;
}
