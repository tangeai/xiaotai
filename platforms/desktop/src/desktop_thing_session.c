#include "desktop_thing_session.h"

#include <cJSON.h>
#include <openssl/crypto.h>
#include <string.h>

static void reset_transport(desktop_thing_session_t *session)
{
    desktop_thing_mqtt_close(&session->mqtt);
    if (session->rtc_open) session->rtc.close(session->rtc.call.context);
    session->rtc_open = false;
    session->rtc_ready = false;
    session->profile_confirmed = false;
    session->profile_at = session->heartbeat_at = session->heartbeat_sequence = 0;
    session->inbox_head = session->inbox_count = 0;
    OPENSSL_cleanse(session->authorization, sizeof(session->authorization));
    OPENSSL_cleanse(session->inbox, sizeof(session->inbox));
}

static bool report_device(void *context, uint32_t generation, bool signed_report)
{
    (void)generation;
    desktop_thing_session_t *session = context;
    reset_transport(session);
    desktop_thing_identity_t identity = session->identity;
    if (!signed_report) {
        OPENSSL_cleanse(identity.id, sizeof(identity.id));
        OPENSSL_cleanse(identity.key, sizeof(identity.key));
    }
    session->has_report = desktop_thing_report(&session->services, &identity, &session->report);
    OPENSSL_cleanse(&identity, sizeof(identity));
    return session->has_report;
}

static void receive_mqtt(void *context, uint32_t generation, const char *payload, size_t length)
{
    desktop_thing_session_t *session = context;
    if (length >= DESKTOP_THING_MESSAGE_SIZE || memchr(payload, '\0', length)) return;
    if (session->inbox_count == DESKTOP_THING_MESSAGES) {
        session->mqtt.error = -1;
        return;
    }
    desktop_thing_message_t *message = &session->inbox[(session->inbox_head + session->inbox_count++) %
                                                       DESKTOP_THING_MESSAGES];
    message->generation = generation;
    memcpy(message->bytes, payload, length);
    message->bytes[length] = '\0';
}

static bool listen_grant(void *context, uint32_t generation, const char *client, const char *token)
{
    desktop_thing_session_t *session = context;
    return desktop_thing_mqtt_open(&session->mqtt, &session->services, generation, true,
                                   client, token, receive_mqtt, session);
}

static bool store_grant(void *context, const char *id, const char *key)
{
    desktop_thing_session_t *session = context;
    desktop_thing_identity_t next = session->identity;
    if (strlen(id) >= sizeof(next.id) || strlen(key) >= sizeof(next.key)) return false;
    memset(next.id, 0, sizeof(next.id));
    memset(next.key, 0, sizeof(next.key));
    memcpy(next.id, id, strlen(id));
    memcpy(next.key, key, strlen(key));
    const bool saved = desktop_identity_save(&next);
    if (saved) session->identity = next;
    OPENSSL_cleanse(&next, sizeof(next));
    return saved;
}

static bool acknowledge_grant(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    return session->mqtt.generation == generation && desktop_thing_mqtt_ack(&session->mqtt);
}

static bool connect_identity(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    reset_transport(session);
    const int code = desktop_thing_token(&session->services, &session->identity,
                                        session->authorization, sizeof(session->authorization));
    session->identity_revoked = code == 6006;
    if (session->identity_revoked) return true;
    if (code != 200 || !desktop_thing_mqtt_open(&session->mqtt, &session->services, generation, false,
                       session->identity.id, session->authorization, receive_mqtt, session)) return false;
    session->rtc_open = session->rtc.open(session->rtc.call.context, session->services.rtc, &session->identity);
    if (!session->rtc_open) reset_transport(session);
    return session->rtc_open;
}

static void close_grant(void *context)
{
    desktop_thing_session_t *session = context;
    desktop_thing_mqtt_close(&session->mqtt);
}

static bool request_call_info(void *context, uint32_t generation, const char *peer, const char *room)
{
    desktop_thing_session_t *session = context;
    if (!desktop_thing_call_info(&session->services, session->authorization, peer, room,
        session->rtc_peer, sizeof(session->rtc_peer), session->rtc_token, sizeof(session->rtc_token))) return false;
    session->call_info_generation = generation;
    return true;
}

static bool connect_call_rtc(void *context, uint32_t generation, const char *peer, const char *token)
{
    desktop_thing_session_t *session = context;
    return session->rtc.call.connect_rtc(session->rtc.call.context, generation, peer, token);
}

static bool start_call_audio(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    return session->rtc.call.start_audio(session->rtc.call.context, generation);
}

static void close_call_rtc(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    session->call_info_generation = 0;
    OPENSSL_cleanse(session->rtc_token, sizeof(session->rtc_token));
    session->rtc.call.close_call(session->rtc.call.context, generation);
}

static void notify_call_end(void *context, const char *room, const char *reason, bool accepted)
{
    desktop_thing_session_t *session = context;
    (void)desktop_thing_call_end(&session->services, session->authorization, room, reason, accepted);
}

static void receive_grant(desktop_thing_session_t *session, const desktop_thing_message_t *message)
{
    cJSON *json = cJSON_ParseWithOpts(message->bytes, NULL, true);
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(json, "type");
    const cJSON *payload = cJSON_GetObjectItemCaseSensitive(json, "payload");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(payload, "device_id");
    const cJSON *key = cJSON_GetObjectItemCaseSensitive(payload, "device_key");
    if (cJSON_IsString(type) && strcmp(type->valuestring, "auth_grant") == 0 &&
        (!payload || cJSON_IsNull(payload) || cJSON_IsObject(payload)) &&
        (!id || cJSON_IsNull(id) || cJSON_IsString(id)) &&
        (!key || cJSON_IsNull(key) || cJSON_IsString(key)))
        xiaotai_device_binding_grant(&session->binding, message->generation,
            cJSON_IsString(id) ? id->valuestring : NULL, cJSON_IsString(key) ? key->valuestring : NULL);
    cJSON_Delete(json);
}

typedef struct {
    desktop_thing_session_t *session;
    uint32_t now_ms;
} signal_context_t;

static void receive_signal(const xiaotai_signal_view_t *signal, void *context)
{
    signal_context_t *event = context;
    if (signal->type == XIAOTAI_SIGNAL_UNBIND) event->session->identity_revoked = true;
    else xiaotai_device_core_signal(&event->session->core, signal, event->now_ms);
}

static bool deadline_due(uint32_t now, uint32_t deadline)
{
    return !deadline || (int32_t)(now - deadline) >= 0;
}

static void maintain_online(desktop_thing_session_t *session, uint32_t now, uint32_t wall_seconds)
{
    if (deadline_due(now, session->heartbeat_at)) {
        desktop_thing_mqtt_heartbeat(&session->mqtt, ++session->heartbeat_sequence, wall_seconds);
        session->heartbeat_at = now + 30000U;
    }
    const bool capture = session->core.capture_available, playback = session->core.playback_available;
    if ((!session->profile_confirmed || session->reported_capture != capture ||
         session->reported_playback != playback) && deadline_due(now, session->profile_at)) {
        session->profile_confirmed = desktop_thing_voice_profile(&session->services, session->authorization,
                                                                 capture, playback);
        session->reported_capture = capture;
        session->reported_playback = playback;
        session->profile_at = now + 5000U;
    }
    if (session->profile_confirmed)
        xiaotai_device_binding_connected(&session->binding, session->binding.generation, true, false);
    xiaotai_device_core_online(&session->core, session->binding.state == XIAOTAI_BINDING_ONLINE, now);
}

bool desktop_thing_session_open(desktop_thing_session_t *session, const char *discovery,
                                const desktop_thing_rtc_port_t *rtc)
{
    *session = (desktop_thing_session_t){.rtc = *rtc};
    const desktop_identity_result_t result = desktop_identity_load(&session->identity);
    if (result == DESKTOP_IDENTITY_ERROR) return false;
    if (!desktop_thing_discover(discovery, &session->services)) return false;
    if (result == DESKTOP_IDENTITY_MISSING &&
        (!desktop_thing_generate_mac(session->identity.mac) || !desktop_identity_save(&session->identity)))
        return false;
    const xiaotai_device_binding_port_t port = {
        .context = session, .report = report_device, .listen_grant = listen_grant,
        .store_grant = store_grant, .ack_grant = acknowledge_grant,
        .connect_identity = connect_identity, .close_grant = close_grant,
    };
    xiaotai_device_binding_init(&session->binding, &port);
    const xiaotai_device_call_port_t call = {
        .context = session, .request_info = request_call_info, .connect_rtc = connect_call_rtc,
        .start_audio = start_call_audio, .close_call = close_call_rtc, .notify_end = notify_call_end,
    };
    xiaotai_device_core_init(&session->core, &call);
    xiaotai_device_binding_begin(&session->binding, session->identity.id[0] != '\0');
    return session->binding.state != XIAOTAI_BINDING_FAILED;
}

void desktop_thing_session_poll(desktop_thing_session_t *session, uint32_t now, uint32_t wall_seconds)
{
    xiaotai_device_binding_t *binding = &session->binding;
    xiaotai_device_binding_tick(binding, wall_seconds);
    if (session->has_report) {
        session->has_report = false;
        xiaotai_device_binding_reported(binding, binding->generation, session->report.code,
            session->report.client, session->report.token, wall_seconds);
        OPENSSL_cleanse(&session->report, sizeof(session->report));
    }
    if (session->mqtt.client) {
        if (!desktop_thing_mqtt_poll(&session->mqtt, 0)) {
            if (session->mqtt.temporary) {
                xiaotai_device_binding_listening(binding, binding->generation, false);
                xiaotai_device_binding_tick(binding, binding->code_expiry);
            } else {
                xiaotai_device_core_online(&session->core, false, now);
                xiaotai_device_binding_connected(binding, binding->generation, false, false);
                reset_transport(session);
            }
        } else if (session->mqtt.temporary && session->mqtt.ready) {
            xiaotai_device_binding_listening(binding, session->mqtt.generation, true);
        }
    }
    while (session->inbox_count) {
        desktop_thing_message_t *message = &session->inbox[session->inbox_head];
        session->inbox_head = (session->inbox_head + 1) % DESKTOP_THING_MESSAGES;
        --session->inbox_count;
        if (message->generation == binding->generation) {
            if (session->mqtt.temporary) receive_grant(session, message);
            else {
                signal_context_t context = {.session = session, .now_ms = now};
                xiaotai_signal_decode(message->bytes, receive_signal, &context);
            }
        }
        OPENSSL_cleanse(message, sizeof(*message));
    }
    if (session->mqtt.temporary && session->mqtt.acknowledged)
        xiaotai_device_binding_acknowledged(binding, session->mqtt.generation, true);
    if (session->identity_revoked) {
        session->identity_revoked = false;
        xiaotai_device_core_online(&session->core, false, now);
        xiaotai_device_binding_connected(binding, binding->generation, false, true);
    } else if (session->mqtt.ready && !session->mqtt.temporary && session->rtc_ready) {
        maintain_online(session, now, wall_seconds);
    }
    xiaotai_device_core_tick(&session->core, now);
    if (session->call_info_generation) {
        const uint32_t generation = session->call_info_generation;
        session->call_info_generation = 0;
        xiaotai_device_core_call_info(&session->core, generation, session->rtc_peer, session->rtc_token, now);
        OPENSSL_cleanse(session->rtc_token, sizeof(session->rtc_token));
    }
}

void desktop_thing_session_rtc_ready(desktop_thing_session_t *session, bool ready, uint32_t now)
{
    session->rtc_ready = ready;
    if (!ready) {
        xiaotai_device_core_online(&session->core, false, now);
        xiaotai_device_binding_connected(&session->binding, session->binding.generation, false, false);
    }
}

void desktop_thing_session_close(desktop_thing_session_t *session, uint32_t now)
{
    xiaotai_device_core_online(&session->core, false, now);
    reset_transport(session);
    OPENSSL_cleanse(&session->identity, sizeof(session->identity));
    OPENSSL_cleanse(&session->report, sizeof(session->report));
}
