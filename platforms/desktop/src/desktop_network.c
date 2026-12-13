#include "desktop_network.h"
#include "desktop_ui_logic.h"
#include "desktop_tirtc.h"
#include "desktop_debug.h"

#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <mosquitto.h>
#include <openssl/crypto.h>
#if !defined(_WIN32)
#include <signal.h>
#endif
#include <time.h>

typedef struct {
    xiaotai_room_action_t action;
    char body[64];
} room_intent_t;

struct desktop_network {
    desktop_thing_identity_t *initial_identity;
    room_intent_t room_queue[8];
    unsigned room_count;
    uint8_t visit_tx[14];
    uint32_t visit_generation, visit_time;
    bool dial_video;
    xiaotai_contact_t dial;
    SDL_Thread *thread;
    SDL_Mutex *lock;
    char endpoint[256], library[1024];
    desktop_network_view_t view;
    desktop_audio_settings_t audio_settings;
    desktop_network_intent_t intent;
    desktop_pairing_action_t pairing_action;
    uint32_t intent_generation;
    bool intent_pending;
    bool capture, playback, stopping;
};

void desktop_network_visit(desktop_network_t *network, uint32_t generation, const uint8_t packet[14])
{
    SDL_LockMutex(network->lock);
    if (network->view.visit_role && generation == network->view.call_generation) {
        memcpy(network->visit_tx, packet, 14);
        network->visit_generation = generation;
        network->visit_time = (uint32_t)SDL_GetTicks();
    }
    SDL_UnlockMutex(network->lock);
}

static void publish_view(desktop_network_t *network, desktop_tirtc_t *rtc, const desktop_thing_session_t *session, uint32_t now)
{
    const xiaotai_runtime_t *runtime = &session->core.runtime;
    desktop_network_view_t view = {
        .binding = session->binding.state,
        .owner = runtime->owner,
        .call = runtime->state,
        .error = session->error,
        .call_generation = runtime->generation,
        .pairing_pending = session->identity.pending_client[0] != '\0',
        .audio_available = session->core.capture_available && session->core.playback_available,
        .rtc_ready = session->rtc_ready,
        .mqtt_ready = session->mqtt.ready && !session->mqtt.temporary,
        .ai_phase = session->ai.view.phase,
        .ai_emotion_tag_present = session->ai.view.emotion_tag_present,
        .ai_draining = session->ai.end_drain.pending || session->ai.remote_draining,
        .ai_reject = session->ai.last_reject,
        .ai_end_reason = session->ai.last_end_reason,
        .watch_count=session->watch_count, .watch_denied=session->watch_denied,
        .wx_trace = session->wx_trace, .wx_result = session->wx_result,
#if XIAOTAI_MAC_VIDEO
        .video = session->core.call.voip.video || !strcmp(session->core.call.device.type,"video"),
#endif
        .wechat = runtime->owner == XIAOTAI_OWNER_WECHAT_VOIP ||
                  runtime->pending_incoming == XIAOTAI_OWNER_WECHAT_VOIP,
        .room_error = session->room_error, .dial_error = session->dial_error,
        .contacts = session->contacts,
        .contacts_loaded = session->contacts_loaded,
        .contacts_loading = session->contacts_loading,
        .contacts_error = session->contacts_error,
    };
    SDL_strlcpy(view.device_id, session->identity.id, sizeof(view.device_id));
    SDL_strlcpy(view.ai_emotion, session->ai.view.emotion, sizeof(view.ai_emotion));
    view.ai_view = session->ai.view;
    if (session->rtc.ai_stats) {
        session->rtc.ai_stats(session->rtc.call.context, &view.ai_tx_frames, &view.ai_rx_frames, &view.ai_columns);
    }
    if (xiaotai_runtime_has_incoming(runtime)) {
        view.offer_generation = runtime->pending_generation;
    }
    xiaotai_room_snapshot(&session->room, &view.room);
    const char *id = view.wechat ? session->core.call.voip.outbound_openid : session->core.call.device.peer_id;
    SDL_strlcpy(view.caller, view.wechat ? "微信联系人" : id, sizeof(view.caller));
    for (size_t i = 0; i < view.contacts.count; ++i) {
        const xiaotai_contact_t *c = &view.contacts.entries[i];
        if ((c->type == XIAOTAI_CONTACT_VOIP) == view.wechat && !SDL_strcmp(c->id, id)) {
            SDL_strlcpy(view.caller, c->name, sizeof(view.caller));
            break;
        }
    }
    if (view.binding == XIAOTAI_BINDING_WAITING_GRANT && session->binding.code_expiry > now) {
        SDL_strlcpy(view.code, session->binding.code, sizeof(view.code));
        view.code_remaining = session->binding.code_expiry - now;
    }
    SDL_LockMutex(network->lock);
    if (view.owner == XIAOTAI_OWNER_DEVICE_CALL && view.call == XIAOTAI_STATE_CALL_ACTIVE && !view.video) {
        view.visit_role = session->core.call.device.outbound ? 2 : 1;
        const uint32_t tick = (uint32_t)SDL_GetTicks();
        uint8_t out[14];
        const bool pending = network->visit_generation == view.call_generation && tick - network->visit_time <= 1000U;
        if (pending) memcpy(out, network->visit_tx, 14);
        const uint32_t stamp = network->visit_time;
        SDL_UnlockMutex(network->lock);
        const bool sent = desktop_tirtc_visit(rtc, view.call_generation, pending ? out : NULL, view.visit_rx, tick);
        SDL_LockMutex(network->lock);
        if (sent && stamp == network->visit_time) network->visit_generation = 0;
    } else network->visit_generation = 0;
    // A cancelled offer or failed setup may never allocate an SDK stream.
    if (view.owner == XIAOTAI_OWNER_NONE && !view.offer_generation &&
        (network->view.owner != XIAOTAI_OWNER_NONE || network->view.offer_generation ||
         view.call_generation != network->view.call_generation)) desktop_debug_end();
    network->view = view;
    SDL_UnlockMutex(network->lock);
}

static void failed(desktop_network_t *network, desktop_binding_error_t error, bool retrying, bool sdk_missing)
{
    SDL_LockMutex(network->lock);
    network->view = (desktop_network_view_t){
        .binding = XIAOTAI_BINDING_FAILED,
        .error = error,
        .retrying = retrying,
        .sdk_missing = sdk_missing,
    };
    SDL_UnlockMutex(network->lock);
}

static bool network_stopping(void *context)
{
    desktop_network_t *network = context;
    SDL_LockMutex(network->lock);
    const bool stopping = network->stopping;
    SDL_UnlockMutex(network->lock);
    return stopping;
}

static bool wait_for_retry(desktop_network_t *network, unsigned delay_ms)
{
    const Uint64 expires = SDL_GetTicks() + delay_ms;
    while (SDL_GetTicks() < expires) {
        if (network_stopping(network)) return false;
        SDL_Delay(25);
    }
    return true;
}

static void release_initial_identity(desktop_network_t *network)
{
    if (!network->initial_identity) return;
    OPENSSL_cleanse(network->initial_identity,sizeof(*network->initial_identity));
    SDL_free(network->initial_identity);
    network->initial_identity=NULL;
}

static int run_network(void *context)
{
    desktop_network_t *network = context;
    const bool curl_ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    const bool mqtt_ready = mosquitto_lib_init() == MOSQ_ERR_SUCCESS;
    desktop_tirtc_t *rtc = curl_ready && mqtt_ready ? desktop_tirtc_create(network->library) : NULL;
    desktop_thing_session_t *session = rtc ? SDL_calloc(1, sizeof(*session)) : NULL;
    if (rtc && session) {
        const desktop_thing_rtc_port_t port = desktop_tirtc_port(rtc);
        unsigned retry_delay = 2000;
        uint32_t call_generation = 0, offer_generation = 0;
        desktop_thing_http_cancel_with(network_stopping, network);
        bool reconnect;
        do {
            const bool opened = desktop_thing_session_open_authorized(session,network->endpoint,&port,
                                                                       network->initial_identity);
            release_initial_identity(network);
            if (opened) {
                session->core.runtime.generation = call_generation;
                session->core.runtime.pending_generation = offer_generation;
            }
            bool stopping = false;
            while (opened) {
                SDL_LockMutex(network->lock);
                stopping = network->stopping;
                const bool capture = network->capture, playback = network->playback;
                const desktop_audio_settings_t audio_cfg = network->audio_settings;
                const bool video = network->dial_video;
                const xiaotai_contact_t dial = network->dial;
                network->dial = (xiaotai_contact_t){0};
                room_intent_t rooms[SDL_arraysize(network->room_queue)];
                const unsigned room_count = network->room_count;
                SDL_memcpy(rooms, network->room_queue, sizeof(rooms));
                SDL_memset(network->room_queue, 0, sizeof(rooms));
                network->room_count = 0;
                const bool has_intent = network->intent_pending;
                const uint32_t generation = network->intent_generation;
                const desktop_network_intent_t intent = network->intent;
                const desktop_pairing_action_t pairing = network->pairing_action;
                network->pairing_action = DESKTOP_PAIRING_NONE;
                network->intent_generation = 0;
                network->intent_pending = false;
                SDL_UnlockMutex(network->lock);
                if (stopping) break;
                const uint32_t now = (uint32_t)SDL_GetTicks(), wall = (uint32_t)time(NULL);
                desktop_thing_session_audio_settings(session, &audio_cfg);
                xiaotai_device_core_audio(&session->core, capture, playback, now);
                xiaotai_device_ai_audio(&session->ai, capture, playback, now);
                session->now_ms = now;
                for (unsigned i = 0; i < room_count; ++i) {
                    const xiaotai_room_action_t action = rooms[i].action;
                    if (action == XIAOTAI_ROOM_ACTION_SYNC || action == XIAOTAI_ROOM_ACTION_JOIN ||
                        action == XIAOTAI_ROOM_ACTION_CREATE || action == XIAOTAI_ROOM_ACTION_LEAVE)
                        session->room_error = false;
                    if (xiaotai_room_action(&session->room, action, rooms[i].body) &&
                        action != XIAOTAI_ROOM_ACTION_TALK_STOP) session->room_error = true;
                }
                if (dial.id[0] && !desktop_thing_session_dial_media(session, &dial, now, video) &&
                    session->core.runtime.owner == XIAOTAI_OWNER_NONE) desktop_debug_end();
                if (has_intent) {
                    switch (intent) {
                    case DESKTOP_NETWORK_ACCEPT:
                        xiaotai_device_core_tick(&session->core,now);
                        if (!xiaotai_runtime_has_incoming(&session->core.runtime) ||
                            generation != session->core.runtime.pending_generation || !capture || !playback) break;
                        if (session->room.foreground)
                            xiaotai_room_action(&session->room, XIAOTAI_ROOM_ACTION_END, NULL);
                        if (session->core.runtime.owner == XIAOTAI_OWNER_AI)
                            desktop_thing_session_ai_stop(session, session->core.runtime.generation, now);
                        if (session->core.runtime.owner==XIAOTAI_OWNER_STREAM)
                            desktop_tirtc_end_watch(rtc,session);
                        xiaotai_device_core_accept(&session->core, generation, now);
                        break;
                    case DESKTOP_NETWORK_REJECT:
                        xiaotai_device_core_reject(&session->core, generation);
                        break;
                    case DESKTOP_NETWORK_HANGUP:
                        xiaotai_device_core_hangup(&session->core, generation, now);
                        break;
                    case DESKTOP_NETWORK_AI_START:
                        if (desktop_thing_session_ai_start(session, now) != XIAOTAI_AI_REJECT_NONE &&
                            session->core.runtime.owner == XIAOTAI_OWNER_NONE) desktop_debug_end();
                        break;
                    case DESKTOP_NETWORK_AI_STOP:
                        desktop_thing_session_ai_stop(session,
                            generation ? generation : session->core.runtime.generation, now);
                        break;
                    case DESKTOP_NETWORK_REFRESH_CONTACTS:
                        (void)desktop_thing_session_refresh_contacts(session);
                        break;
                    }
                }
                if (pairing != DESKTOP_PAIRING_NONE) desktop_thing_session_pairing(session, pairing, now);
                desktop_tirtc_poll(rtc, session, now);
                desktop_thing_session_poll(session, now, wall);
                if (session->binding.state == XIAOTAI_BINDING_FAILED) break;
                publish_view(network, rtc, session, wall);
                if (session->binding.state == XIAOTAI_BINDING_ONLINE) retry_delay = 2000;
                SDL_Delay(5);
            }
            call_generation = session->core.runtime.generation;
            offer_generation = session->core.runtime.pending_generation;
            const bool storage_blocked = !opened && session->error == DESKTOP_BINDING_STORAGE;
            reconnect = !stopping && !network_stopping(network) && !storage_blocked;
            if (reconnect || storage_blocked) failed(network, session->error, reconnect, false);
            desktop_thing_session_close(session, (uint32_t)SDL_GetTicks());
            desktop_debug_end();
            reconnect = reconnect && !desktop_tirtc_restart_required() && wait_for_retry(network, retry_delay);
            if (retry_delay < 16000) retry_delay *= 2;
        } while (reconnect);
        OPENSSL_cleanse(session, sizeof(*session));
        SDL_free(session);
        desktop_tirtc_destroy(rtc);
    } else {
        if (session) SDL_free(session);
        if (rtc) desktop_tirtc_destroy(rtc);
        failed(network, DESKTOP_BINDING_NO_ERROR, false, curl_ready && mqtt_ready);
    }
    release_initial_identity(network);
    if (mqtt_ready) mosquitto_lib_cleanup();
    if (curl_ready) curl_global_cleanup();
    return 0;
}

desktop_network_t *desktop_network_open(const char *endpoint, const char *library)
{
    return desktop_network_open_authorized(endpoint,library,NULL);
}

desktop_network_t *desktop_network_open_authorized(const char *endpoint, const char *library,
    const desktop_thing_identity_t *grant)
{
#if !defined(_WIN32)
    signal(SIGPIPE, SIG_IGN);
#endif
    if (desktop_tirtc_restart_required() || !endpoint || !*endpoint || !library || !*library) return NULL;
    desktop_network_t *network = SDL_calloc(1, sizeof(*network));
    if (!network) return NULL;
    if (grant) {
        network->initial_identity=SDL_malloc(sizeof(*grant));
        if (!network->initial_identity) { SDL_free(network); return NULL; }
        *network->initial_identity=*grant;
    }
    SDL_strlcpy(network->endpoint, endpoint, sizeof(network->endpoint));
    SDL_strlcpy(network->library, library, sizeof(network->library));
    network->audio_settings = (desktop_audio_settings_t){
        .volume = 7, .mic_sensitivity = 4, .speaker_muted = false, .mic_muted = false,
    };
    network->lock = SDL_CreateMutex();
    if (network->lock) network->thread = SDL_CreateThread(run_network, "XiaoTai Thing Connect", network);
    if (network->thread) return network;
    desktop_network_close(network);
    return NULL;
}

bool desktop_network_find_sdk(char *out, size_t capacity)
{
    return desktop_tirtc_find_library(out, capacity);
}

bool desktop_network_preflight(const char *endpoint, const char *library)
{
#if !defined(_WIN32)
    signal(SIGPIPE, SIG_IGN);
#endif
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) return SDL_SetError("HTTP initialization failed");
    desktop_thing_services_t services;
    bool verified = desktop_thing_discover(endpoint, &services);
    curl_global_cleanup();
    if (!verified) return SDL_SetError("HTTPS service discovery failed");
    desktop_tirtc_t *rtc = desktop_tirtc_create(library);
    if (!rtc) return false;
    verified = desktop_tirtc_check_abi(rtc);
    desktop_tirtc_destroy(rtc);
    if (verified) SDL_Log("HTTPS service discovery (incl. ai-srv), MQTT TLS endpoint and TiRTC v2.6.3 ABI checks passed");
    return verified;
}

desktop_network_view_t desktop_network_view(desktop_network_t *network)
{
    if (!network) return (desktop_network_view_t){0};
    SDL_LockMutex(network->lock);
    const desktop_network_view_t view = network->view;
    SDL_UnlockMutex(network->lock);
    return view;
}

void desktop_network_audio(desktop_network_t *network, bool capture, bool playback)
{
    if (!network) return;
    SDL_LockMutex(network->lock);
    network->capture = capture;
    network->playback = playback;
    SDL_UnlockMutex(network->lock);
}

void desktop_network_settings(desktop_network_t *network, const desktop_audio_settings_t *settings)
{
    if (!network || !settings) return;
    SDL_LockMutex(network->lock);
    network->audio_settings = *settings;
    SDL_UnlockMutex(network->lock);
}

void desktop_network_action(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation)
{
    if (!network) return;
    SDL_LockMutex(network->lock);
    if (!network->intent_pending) {
        network->intent = intent;
        network->intent_generation = generation;
        network->intent_pending = true;
    }
    SDL_UnlockMutex(network->lock);
}

void desktop_network_intent(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation)
{
    if (!network || !generation) return;
    desktop_network_action(network, intent, generation);
}

bool desktop_network_dial(desktop_network_t *network, const xiaotai_contact_t *contact)
{
    return desktop_network_dial_media(network, contact, false);
}

bool desktop_network_dial_media(desktop_network_t *network, const xiaotai_contact_t *contact, bool video)
{
#if !XIAOTAI_MAC_VIDEO
    if (video) return false;
#endif
    if (video && (!contact || (contact->type != XIAOTAI_CONTACT_VOIP &&
                              (contact->type != XIAOTAI_CONTACT_DEVICE || !contact->online)))) return false;
    if (!network || !contact || !contact->id[0] || (contact->type == XIAOTAI_CONTACT_DEVICE && !contact->online)) return false;
    SDL_LockMutex(network->lock);
    const desktop_network_view_t *v = &network->view;
    bool ok = v->binding == XIAOTAI_BINDING_ONLINE && v->audio_available && v->rtc_ready &&
              v->mqtt_ready && v->owner == XIAOTAI_OWNER_NONE && !v->offer_generation &&
              !network->dial.id[0] && (contact->type == XIAOTAI_CONTACT_DEVICE || contact->model_id[0]);
    if (ok) { network->dial = *contact; network->dial_video = video; }
    SDL_UnlockMutex(network->lock);
    return ok;
}

bool desktop_network_room(desktop_network_t *network, xiaotai_room_action_t action,
                          const char *code, const char *password)
{
    if (!network || action < XIAOTAI_ROOM_ACTION_CREATE || action > XIAOTAI_ROOM_ACTION_END ||
        !desktop_ui_room_valid(action == XIAOTAI_ROOM_ACTION_JOIN, code, password)) return false;
    room_intent_t intent = {.action = action};
    if (action == XIAOTAI_ROOM_ACTION_JOIN) {
        SDL_snprintf(intent.body, sizeof(intent.body), "{\"room_code\":\"%s\",\"password\":\"%s\"}",
                     code, password ? password : "");
    } else if (action == XIAOTAI_ROOM_ACTION_CREATE) {
        SDL_snprintf(intent.body, sizeof(intent.body), "{\"password\":\"%s\"}", password ? password : "");
    }
    SDL_LockMutex(network->lock);
    const bool stop = action == XIAOTAI_ROOM_ACTION_TALK_STOP || action == XIAOTAI_ROOM_ACTION_END;
    const desktop_network_view_t *v = &network->view;
    bool ok = stop || (v->binding == XIAOTAI_BINDING_ONLINE && v->mqtt_ready && v->rtc_ready &&
                       (v->owner == XIAOTAI_OWNER_NONE || v->owner == XIAOTAI_OWNER_ROOM) &&
                       (action != XIAOTAI_ROOM_ACTION_TALK_START || v->room.joined));
    if (network->room_count == SDL_arraysize(network->room_queue)) {
        if (stop) --network->room_count;
        else ok = false;
    }
    if (ok) network->room_queue[network->room_count++] = intent;
    SDL_UnlockMutex(network->lock);
    return ok;
}

void desktop_network_pairing(desktop_network_t *network, desktop_pairing_action_t action)
{
    if (!network) return;
    SDL_LockMutex(network->lock);
    if (network->view.binding == XIAOTAI_BINDING_ONLINE && network->view.pairing_pending)
        network->pairing_action = action;
    SDL_UnlockMutex(network->lock);
}

void desktop_network_close(desktop_network_t *network)
{
    if (!network) return;
    if (network->thread) {
        SDL_LockMutex(network->lock);
        network->stopping = true;
        SDL_UnlockMutex(network->lock);
        SDL_WaitThread(network->thread, NULL);
    }
    release_initial_identity(network);
    if (network->lock) SDL_DestroyMutex(network->lock);
    SDL_free(network);
}
