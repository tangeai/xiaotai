#include "desktop_thing_session.h"
#include "xiaotai_binding_countdown.h"

#include <SDL3/SDL.h>
#include <cJSON.h>
#include <openssl/crypto.h>
#include <string.h>

enum { REQUEST_CAPACITY = 12, CONTACTS_JSON_CAPACITY = 16384 };
typedef enum {
    REQUEST_INFO,
    REQUEST_PROFILE,
    REQUEST_END,
    REQUEST_AI_TOKEN,
    REQUEST_CONTACTS,
} request_kind_t;

typedef struct {
    request_kind_t kind;
    uint32_t call_generation;
    char peer[XIAOTAI_CALL_PEER_ID_SIZE], room[XIAOTAI_CALL_ROOM_ID_SIZE], reason[32];
    bool capture, playback, accepted;
} http_request_t;

typedef struct {
    http_request_t request;
    bool success;
    char peer[512], token[XIAOTAI_VOIP_TOKEN_SIZE], role_id[65];
} http_result_t;

typedef struct {
    bool success;
    char json[CONTACTS_JSON_CAPACITY];
} contacts_result_t;

struct desktop_thing_requests {
    SDL_Thread *thread;
    SDL_Mutex *lock;
    SDL_Condition *wake;
    SDL_AtomicInt stopping;
    desktop_thing_services_t services;
    char authorization[2048];
    http_request_t queue[REQUEST_CAPACITY];
    http_result_t info, profile, ai_token;
    contacts_result_t contacts;
    unsigned count;
    bool info_ready, profile_ready, ai_token_ready, contacts_ready;
};

static bool requests_stopping(void *context)
{
    desktop_thing_requests_t *worker = context;
    return SDL_GetAtomicInt(&worker->stopping) != 0;
}

static int run_requests(void *context)
{
    desktop_thing_requests_t *worker = context;
    desktop_thing_http_cancel_with(requests_stopping, worker);
    SDL_LockMutex(worker->lock);
    while (!requests_stopping(worker)) {
        if (!worker->count) {
            SDL_WaitCondition(worker->wake, worker->lock);
            continue;
        }
        const http_request_t request = worker->queue[0];
        --worker->count;
        memmove(worker->queue, worker->queue + 1, worker->count * sizeof(worker->queue[0]));
        SDL_UnlockMutex(worker->lock);
        http_result_t result = {.request = request};
        contacts_result_t *contacts_res = NULL;
        switch (request.kind) {
        case REQUEST_INFO:
            result.success = desktop_thing_call_info(&worker->services, worker->authorization,
                request.peer, request.room, result.peer, sizeof(result.peer), result.token, sizeof(result.token));
            break;
        case REQUEST_PROFILE:
            result.success = desktop_thing_voice_profile(&worker->services, worker->authorization,
                                                         request.capture, request.playback);
            break;
        case REQUEST_END:
            if (!desktop_thing_call_end(&worker->services, worker->authorization,
                                        request.room, request.reason, request.accepted) && !requests_stopping(worker))
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Device call end notification failed");
            break;
        case REQUEST_AI_TOKEN:
            result.success = desktop_thing_ai_token(&worker->services, worker->authorization,
                result.peer, sizeof(result.peer), result.token, sizeof(result.token),
                result.role_id, sizeof(result.role_id));
            break;
        case REQUEST_CONTACTS:
            contacts_res = SDL_calloc(1, sizeof(*contacts_res));
            if (contacts_res) {
                contacts_res->success = desktop_thing_contacts(&worker->services, worker->authorization,
                    contacts_res->json, sizeof(contacts_res->json));
            }
            break;
        }
        SDL_LockMutex(worker->lock);
        if (request.kind == REQUEST_INFO) {
            OPENSSL_cleanse(&worker->info, sizeof(worker->info));
            worker->info = result;
            worker->info_ready = true;
        } else if (request.kind == REQUEST_PROFILE) {
            worker->profile = result;
            worker->profile_ready = true;
        } else if (request.kind == REQUEST_AI_TOKEN) {
            OPENSSL_cleanse(&worker->ai_token, sizeof(worker->ai_token));
            worker->ai_token = result;
            worker->ai_token_ready = true;
        } else if (request.kind == REQUEST_CONTACTS) {
            worker->contacts.success = contacts_res && contacts_res->success;
            if (worker->contacts.success) {
                memcpy(worker->contacts.json, contacts_res->json, sizeof(worker->contacts.json));
            } else {
                worker->contacts.json[0] = '\0';
            }
            worker->contacts_ready = true;
        }
        OPENSSL_cleanse(&result, sizeof(result));
        if (contacts_res) {
            OPENSSL_cleanse(contacts_res, sizeof(*contacts_res));
            SDL_free(contacts_res);
        }
    }
    SDL_UnlockMutex(worker->lock);
    return 0;
}

static void close_requests(desktop_thing_requests_t *worker)
{
    if (!worker) return;
    if (worker->thread) {
        SDL_LockMutex(worker->lock);
        SDL_SetAtomicInt(&worker->stopping, 1);
        SDL_SignalCondition(worker->wake);
        SDL_UnlockMutex(worker->lock);
        SDL_WaitThread(worker->thread, NULL);
    }
    SDL_DestroyCondition(worker->wake);
    SDL_DestroyMutex(worker->lock);
    OPENSSL_cleanse(worker, sizeof(*worker));
    SDL_free(worker);
}

static bool submit_request(desktop_thing_session_t *session, const http_request_t *request)
{
    if (!session->requests) {
        desktop_thing_requests_t *worker = SDL_calloc(1, sizeof(*worker));
        if (!worker) return false;
        worker->services = session->services;
        memcpy(worker->authorization, session->authorization, sizeof(worker->authorization));
        worker->lock = SDL_CreateMutex();
        worker->wake = SDL_CreateCondition();
        if (worker->lock && worker->wake)
            worker->thread = SDL_CreateThread(run_requests, "XiaoTai HTTP", worker);
        if (!worker->thread) {
            close_requests(worker);
            return false;
        }
        session->requests = worker;
    }
    desktop_thing_requests_t *worker = session->requests;
    SDL_LockMutex(worker->lock);
    const unsigned capacity = request->kind == REQUEST_END && !request->accepted ?
                              REQUEST_CAPACITY - 2 : REQUEST_CAPACITY;
    const bool queued = worker->count < capacity;
    if (queued) {
        worker->queue[worker->count++] = *request;
        SDL_SignalCondition(worker->wake);
    }
    SDL_UnlockMutex(worker->lock);
    return queued;
}

static void receive_http_results(desktop_thing_session_t *session, uint32_t now)
{
    desktop_thing_requests_t *worker = session->requests;
    if (!worker) return;
    SDL_LockMutex(worker->lock);
    const bool info_ready = worker->info_ready;
    http_result_t info = {0};
    if (info_ready) {
        info = worker->info;
        OPENSSL_cleanse(&worker->info, sizeof(worker->info));
        worker->info_ready = false;
    }
    const bool ai_ready = worker->ai_token_ready;
    http_result_t ai_tok = {0};
    if (ai_ready) {
        ai_tok = worker->ai_token;
        OPENSSL_cleanse(&worker->ai_token, sizeof(worker->ai_token));
        worker->ai_token_ready = false;
    }
    const bool contacts_ready = worker->contacts_ready;
    bool contacts_ok = false;
    char *contacts_json = NULL;
    if (contacts_ready) {
        contacts_ok = worker->contacts.success;
        if (contacts_ok) contacts_json = SDL_strdup(worker->contacts.json);
        worker->contacts_ready = false;
    }
    if (worker->profile_ready) {
        session->profile_pending = false;
        if (worker->profile.success) {
            session->profile_confirmed = true;
            session->reported_capture = worker->profile.request.capture;
            session->reported_playback = worker->profile.request.playback;
        }
        worker->profile_ready = false;
    }
    SDL_UnlockMutex(worker->lock);
    if (info_ready) {
        xiaotai_device_core_call_info(&session->core, info.request.call_generation,
                                      info.success ? info.peer : NULL, info.success ? info.token : NULL, now);
        OPENSSL_cleanse(&info, sizeof(info));
    }
    if (ai_ready) {
        xiaotai_device_ai_token(&session->ai, ai_tok.request.call_generation,
                                ai_tok.success ? ai_tok.peer : NULL,
                                ai_tok.success ? ai_tok.token : NULL,
                                ai_tok.success ? ai_tok.role_id : NULL, now);
        OPENSSL_cleanse(&ai_tok, sizeof(ai_tok));
    }
    if (contacts_ready) {
        session->contacts_loading = false;
        if (contacts_ok && contacts_json &&
            xiaotai_contacts_replace_all_json(&session->contacts, contacts_json) >= 0) {
            session->contacts_loaded = true;
            session->contacts_error = false;
        } else {
            session->contacts_error = true;
        }
        SDL_free(contacts_json);
    }
}

static void reset_transport(desktop_thing_session_t *session)
{
    desktop_thing_mqtt_close(&session->mqtt);
    if (session->rtc_open && session->rtc.close) session->rtc.close(session->rtc.call.context);
    close_requests(session->requests);
    session->requests = NULL;
    session->rtc_open = false;
    session->rtc_ready = false;
    session->profile_confirmed = session->profile_pending = false;
    session->contacts_loading = session->contacts_initial_requested = false;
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
    session->grant_saved = false;
    session->has_report = desktop_thing_report(&session->services, &identity, &session->report);
    if (!session->has_report) session->error = DESKTOP_BINDING_NETWORK;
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
    const bool opened = desktop_thing_mqtt_open(&session->mqtt, &session->services, generation, true,
                                                client, token, receive_mqtt, session);
    if (!opened) session->error = DESKTOP_BINDING_GRANT_INTERRUPTED;
    return opened;
}

static bool save_identity(desktop_thing_session_t *session, const desktop_thing_identity_t *next)
{
    if (!desktop_identity_save(next)) {
        session->error = DESKTOP_BINDING_STORAGE;
        return false;
    }
    session->identity = *next;
    xiaotai_device_ai_set_device_id(&session->ai, session->identity.id);
    return true;
}

static bool save_pending_grant(desktop_thing_session_t *session, const char *id, const char *key)
{
    desktop_thing_identity_t next = session->identity;
    if (strlen(id) >= sizeof(next.id) || strlen(key) >= sizeof(next.key)) return false;
    SDL_strlcpy(next.id, id, sizeof(next.id));
    SDL_strlcpy(next.key, key, sizeof(next.key));
    SDL_strlcpy(next.pending_client, session->report.client, sizeof(next.pending_client));
    SDL_strlcpy(next.pending_token, session->report.token, sizeof(next.pending_token));
    next.broker_confirmed = 0;
    const bool saved = save_identity(session, &next);
    OPENSSL_cleanse(&next, sizeof(next));
    return saved;
}

static bool store_grant(void *context, const char *id, const char *key)
{
    desktop_thing_session_t *session = context;
    session->grant_saved = save_pending_grant(session, id, key);
    return session->grant_saved;
}

static bool acknowledge_grant(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    /* Empty grants during signed rebinding still need a durable ACK target. */
    if (!session->grant_saved && !save_pending_grant(session, session->identity.id, session->identity.key))
        return false;
    if (session->mqtt.generation == generation && desktop_thing_mqtt_ack(&session->mqtt)) return true;
    session->error = DESKTOP_BINDING_GRANT_INTERRUPTED;
    return false;
}

static bool open_identity(desktop_thing_session_t *session, uint32_t generation)
{
    if (!desktop_thing_mqtt_open(&session->mqtt, &session->services, generation, false,
        session->identity.id, session->authorization, receive_mqtt, session)) return false;
    session->rtc_open = session->rtc.open(session->rtc.call.context, session->services.rtc, &session->identity);
    if (!session->rtc_open) reset_transport(session);
    return session->rtc_open;
}

static bool connect_identity(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    reset_transport(session);
    const int code = desktop_thing_token(&session->services, &session->identity,
                                         session->authorization, sizeof(session->authorization));
    session->identity_revoked = code == 6006;
    if (session->identity_revoked) {
        if (xiaotai_binding_token_expiry(session->identity.pending_token) > session->wall_seconds) {
            desktop_thing_identity_t retry = session->identity;
            retry.broker_confirmed = 0;
            session->identity_revoked = false;
            session->error = DESKTOP_BINDING_GRANT_INTERRUPTED;
            (void)save_identity(session, &retry);
            OPENSSL_cleanse(&retry, sizeof(retry));
            return false;
        }
        return true;
    }
    return code == 200 && open_identity(session, generation);
}

static void close_grant(void *context)
{
    desktop_thing_session_t *session = context;
    desktop_thing_mqtt_close(&session->mqtt);
}

static bool request_call_info(void *context, uint32_t generation, const char *peer, const char *room)
{
    desktop_thing_session_t *session = context;
    http_request_t request = {.kind = REQUEST_INFO, .call_generation = generation};
    SDL_strlcpy(request.peer, peer, sizeof(request.peer));
    SDL_strlcpy(request.room, room, sizeof(request.room));
    return submit_request(session, &request);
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
    session->rtc.call.close_call(session->rtc.call.context, generation);
}

static void notify_call_end(void *context, const char *room, const char *reason, bool accepted)
{
    desktop_thing_session_t *session = context;
    http_request_t request = {.kind = REQUEST_END, .accepted = accepted};
    SDL_strlcpy(request.room, room, sizeof(request.room));
    SDL_strlcpy(request.reason, reason, sizeof(request.reason));
    if (!submit_request(session, &request))
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Device call end notification queue is full");
}

static bool request_ai_token(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    http_request_t request = {.kind = REQUEST_AI_TOKEN, .call_generation = generation};
    return submit_request(session, &request);
}

static bool ai_connect_whip(void *context, uint32_t generation, const char *peer, const char *token)
{
    desktop_thing_session_t *session = context;
    return session->rtc.ai.connect_whip &&
           session->rtc.ai.connect_whip(session->rtc.ai.context, generation, peer, token);
}

static bool ai_prepare_media(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    return session->rtc.ai.prepare_media &&
           session->rtc.ai.prepare_media(session->rtc.ai.context, generation);
}

static bool ai_send_command(void *context, uint32_t generation, const char *json, size_t length)
{
    desktop_thing_session_t *session = context;
    return session->rtc.ai.send_command &&
           session->rtc.ai.send_command(session->rtc.ai.context, generation, json, length);
}

static bool ai_start_uplink(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    return session->rtc.ai.start_uplink &&
           session->rtc.ai.start_uplink(session->rtc.ai.context, generation);
}

static void ai_stop_uplink(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    if (session->rtc.ai.stop_uplink)
        session->rtc.ai.stop_uplink(session->rtc.ai.context, generation);
}

static void ai_set_playback_end(void *context, uint32_t generation, bool ended)
{
    desktop_thing_session_t *session = context;
    if (session->rtc.ai.set_playback_end)
        session->rtc.ai.set_playback_end(session->rtc.ai.context, generation, ended);
}

static void ai_begin_round(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    if (session->rtc.ai.begin_round)
        session->rtc.ai.begin_round(session->rtc.ai.context, generation);
}

static bool ai_playback_drained(void *context, uint32_t generation)
{
    desktop_thing_session_t *session = context;
    return !session->rtc.ai.playback_drained ||
           session->rtc.ai.playback_drained(session->rtc.ai.context, generation);
}

static void ai_close_rtc(void *context, uint32_t generation, bool immediate)
{
    desktop_thing_session_t *session = context;
    if (session->rtc.ai.close_ai)
        session->rtc.ai.close_ai(session->rtc.ai.context, generation, immediate);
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

static void set_online_state(desktop_thing_session_t *session, bool online, uint32_t now)
{
    xiaotai_device_core_online(&session->core, online, now);
    xiaotai_device_ai_online(&session->ai, online, now);
}

static void maintain_online(desktop_thing_session_t *session, uint32_t now, uint32_t wall_seconds)
{
    if (deadline_due(now, session->heartbeat_at)) {
        desktop_thing_mqtt_heartbeat(&session->mqtt, ++session->heartbeat_sequence, wall_seconds);
        session->heartbeat_at = now + 30000U;
    }
    const bool capture = session->core.capture_available, playback = session->core.playback_available;
    if (!session->profile_pending && (!session->profile_confirmed || session->reported_capture != capture ||
         session->reported_playback != playback) && deadline_due(now, session->profile_at)) {
        const http_request_t request = {.kind = REQUEST_PROFILE, .capture = capture, .playback = playback};
        session->profile_pending = submit_request(session, &request);
        session->profile_at = now + 5000U;
    }
    if (session->profile_confirmed)
        xiaotai_device_binding_connected(&session->binding, session->binding.generation, true, false);
    const bool online = session->binding.state == XIAOTAI_BINDING_ONLINE;
    set_online_state(session, online, now);
    if (online && !session->contacts_initial_requested && !session->contacts_loading) {
        session->contacts_initial_requested = desktop_thing_session_refresh_contacts(session);
    }
}

bool desktop_thing_session_open(desktop_thing_session_t *session, const char *discovery,
                                const desktop_thing_rtc_port_t *rtc)
{
    *session = (desktop_thing_session_t){
        .rtc = *rtc,
        .audio_settings = {.volume = 7, .mic_sensitivity = 4},
    };
    xiaotai_contacts_init(&session->contacts);
    const desktop_identity_result_t result = desktop_identity_load(&session->identity);
    if (result == DESKTOP_IDENTITY_ERROR) {
        session->error = DESKTOP_BINDING_STORAGE;
        return false;
    }
    if (!desktop_thing_discover(discovery, &session->services)) {
        session->error = DESKTOP_BINDING_NETWORK;
        return false;
    }
    if (result == DESKTOP_IDENTITY_MISSING &&
        (!desktop_thing_generate_mac(session->identity.mac) || !desktop_identity_save(&session->identity))) {
        session->error = DESKTOP_BINDING_STORAGE;
        return false;
    }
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
    const xiaotai_device_ai_port_t ai_port = {
        .context = session,
        .request_token = request_ai_token,
        .connect_whip = ai_connect_whip,
        .prepare_media = ai_prepare_media,
        .send_command = ai_send_command,
        .start_uplink = ai_start_uplink,
        .stop_uplink = ai_stop_uplink,
        .set_playback_end = ai_set_playback_end,
        .begin_round = ai_begin_round,
        .playback_drained = ai_playback_drained,
        .close_ai = ai_close_rtc,
    };
    xiaotai_device_ai_init(&session->ai, &session->core.runtime, &ai_port);
    xiaotai_device_ai_set_device_id(&session->ai, session->identity.id);
    return true;
}

static void begin_binding(desktop_thing_session_t *session, uint32_t wall_seconds)
{
    xiaotai_device_binding_t *binding = &session->binding;
    const desktop_thing_identity_t *identity = &session->identity;
    const uint32_t expiry = xiaotai_binding_token_expiry(identity->pending_token);
    if (!expiry || expiry <= wall_seconds || identity->broker_confirmed) {
        xiaotai_device_binding_begin(binding, identity->id[0] != '\0');
        return;
    }
    binding->generation = 1;
    binding->code_expiry = expiry;
    session->replay_grant = true;
    binding->state = listen_grant(session, binding->generation, identity->pending_client, identity->pending_token) ?
                     XIAOTAI_BINDING_SUBSCRIBING : XIAOTAI_BINDING_FAILED;
}

void desktop_thing_session_poll(desktop_thing_session_t *session, uint32_t now, uint32_t wall_seconds)
{
    xiaotai_device_binding_t *binding = &session->binding;
    session->wall_seconds = wall_seconds;
    if (binding->state == XIAOTAI_BINDING_IDLE) begin_binding(session, wall_seconds);
    if (binding->code_expiry && wall_seconds >= binding->code_expiry)
        session->error = DESKTOP_BINDING_EXPIRED;
    xiaotai_device_binding_tick(binding, wall_seconds);
    receive_http_results(session, now);
    if (session->has_report) {
        session->has_report = false;
        xiaotai_device_binding_reported(binding, binding->generation, session->report.code,
            session->report.client, session->report.token, wall_seconds);
    }
    if (session->mqtt.client) {
        if (!desktop_thing_mqtt_poll(&session->mqtt, 0)) {
            if (session->mqtt.temporary) {
                session->error = DESKTOP_BINDING_GRANT_INTERRUPTED;
                xiaotai_device_binding_listening(binding, binding->generation, false);
                xiaotai_device_binding_tick(binding, binding->code_expiry);
            } else {
                set_online_state(session, false, now);
                xiaotai_device_binding_connected(binding, binding->generation, false, false);
                reset_transport(session);
            }
        } else if (session->mqtt.temporary && session->mqtt.ready) {
            if (session->replay_grant && binding->state == XIAOTAI_BINDING_SUBSCRIBING) {
                binding->state = XIAOTAI_BINDING_WAITING_ACK;
                if (!desktop_thing_mqtt_ack(&session->mqtt)) {
                    session->error = DESKTOP_BINDING_GRANT_INTERRUPTED;
                    xiaotai_device_binding_acknowledged(binding, binding->generation, false);
                }
            } else {
                xiaotai_device_binding_listening(binding, session->mqtt.generation, true);
            }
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
    if (session->mqtt.temporary && session->mqtt.acknowledged) {
        desktop_thing_identity_t received = session->identity;
        if (!received.broker_confirmed) SDL_Log("Device binding ACK received broker PUBACK");
        received.broker_confirmed = 1;
        const bool recorded = received.broker_confirmed == session->identity.broker_confirmed ||
                              save_identity(session, &received);
        OPENSSL_cleanse(&received, sizeof(received));
        session->replay_grant = false;
        OPENSSL_cleanse(&session->report, sizeof(session->report));
        xiaotai_device_binding_acknowledged(binding, session->mqtt.generation, recorded);
    }
    if (session->identity_revoked) {
        session->identity_revoked = false;
        set_online_state(session, false, now);
        xiaotai_device_binding_connected(binding, binding->generation, false, true);
    } else if (session->mqtt.ready && !session->mqtt.temporary && session->rtc_ready) {
        maintain_online(session, now, wall_seconds);
    }
    xiaotai_device_core_tick(&session->core, now);
    xiaotai_device_ai_tick(&session->ai, now);
}

void desktop_thing_session_rtc_ready(desktop_thing_session_t *session, bool ready, uint32_t now)
{
    session->rtc_ready = ready;
    if (!ready) {
        set_online_state(session, false, now);
        xiaotai_device_binding_connected(&session->binding, session->binding.generation, false, false);
    }
}

void desktop_thing_session_pairing(desktop_thing_session_t *session, desktop_pairing_action_t action, uint32_t now)
{
    if (session->binding.state != XIAOTAI_BINDING_ONLINE || !session->identity.pending_client[0] ||
        !xiaotai_runtime_home_allowed(&session->core.runtime)) return;
    if (action == DESKTOP_PAIRING_RETRY) {
        set_online_state(session, false, now);
        xiaotai_device_binding_pair_again(&session->binding);
    } else if (action == DESKTOP_PAIRING_USER_CONFIRMED) {
        desktop_thing_identity_t confirmed = session->identity;
        OPENSSL_cleanse(confirmed.pending_client, sizeof(confirmed.pending_client));
        OPENSSL_cleanse(confirmed.pending_token, sizeof(confirmed.pending_token));
        confirmed.broker_confirmed = 0;
        if (save_identity(session, &confirmed)) session->error = DESKTOP_BINDING_NO_ERROR;
        OPENSSL_cleanse(&confirmed, sizeof(confirmed));
    }
}

void desktop_thing_session_audio_settings(desktop_thing_session_t *session,
                                          const desktop_audio_settings_t *settings)
{
    if (!session || !settings) return;
    session->audio_settings = *settings;
    xiaotai_device_ai_set_mic_muted(&session->ai, settings->mic_muted);
    if (session->rtc.set_audio_settings)
        session->rtc.set_audio_settings(session->rtc.call.context, settings);
}

bool desktop_thing_session_refresh_contacts(desktop_thing_session_t *session)
{
    if (!session || session->binding.state != XIAOTAI_BINDING_ONLINE ||
        !session->authorization[0] || session->contacts_loading) return false;
    const http_request_t request = {.kind = REQUEST_CONTACTS};
    if (!submit_request(session, &request)) return false;
    session->contacts_loading = true;
    session->contacts_error = false;
    return true;
}

xiaotai_ai_reject_t desktop_thing_session_ai_start(desktop_thing_session_t *session, uint32_t now_ms)
{
    if (!session) return XIAOTAI_AI_REJECT_PORT_FAILED;
    if (session->binding.state != XIAOTAI_BINDING_ONLINE || !session->rtc_ready) {
        session->ai.last_reject = XIAOTAI_AI_REJECT_OFFLINE;
        return XIAOTAI_AI_REJECT_OFFLINE;
    }
    return xiaotai_device_ai_start(&session->ai, now_ms);
}

void desktop_thing_session_ai_stop(desktop_thing_session_t *session, uint32_t generation, uint32_t now_ms)
{
    if (!session) return;
    xiaotai_device_ai_stop(&session->ai, generation, now_ms);
}

void desktop_thing_session_close(desktop_thing_session_t *session, uint32_t now)
{
    set_online_state(session, false, now);
    reset_transport(session);
    OPENSSL_cleanse(&session->identity, sizeof(session->identity));
    OPENSSL_cleanse(&session->report, sizeof(session->report));
}
