#include "desktop_network.h"
#include "desktop_tirtc.h"

#include <SDL3/SDL.h>
#include <curl/curl.h>
#include <mosquitto.h>
#include <time.h>

struct desktop_network {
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

static void publish_view(desktop_network_t *network, const desktop_thing_session_t *session, uint32_t now)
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
        .contacts = session->contacts,
        .contacts_loaded = session->contacts_loaded,
        .contacts_loading = session->contacts_loading,
        .contacts_error = session->contacts_error,
    };
    SDL_strlcpy(view.device_id, session->identity.id, sizeof(view.device_id));
    SDL_strlcpy(view.ai_emotion, session->ai.view.emotion, sizeof(view.ai_emotion));
    SDL_strlcpy(view.ai_caption, session->ai.view.caption, sizeof(view.ai_caption));
    if (session->rtc.ai_stats) {
        session->rtc.ai_stats(session->rtc.call.context, &view.ai_tx_frames, &view.ai_rx_frames);
    }
    if (xiaotai_runtime_has_incoming(runtime)) {
        view.offer_generation = runtime->pending_generation;
        SDL_strlcpy(view.caller, session->core.call.device.peer_id, sizeof(view.caller));
    }
    if (view.binding == XIAOTAI_BINDING_WAITING_GRANT && session->binding.code_expiry > now) {
        SDL_strlcpy(view.code, session->binding.code, sizeof(view.code));
        view.code_remaining = session->binding.code_expiry - now;
    }
    SDL_LockMutex(network->lock);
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

static int run_network(void *context)
{
    desktop_network_t *network = context;
    const bool curl_ready = curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK;
    const bool mqtt_ready = mosquitto_lib_init() == MOSQ_ERR_SUCCESS;
    desktop_tirtc_t *rtc = curl_ready && mqtt_ready ? desktop_tirtc_create(network->library) : NULL;
    if (rtc) {
        const desktop_thing_rtc_port_t port = desktop_tirtc_port(rtc);
        desktop_thing_session_t session;
        unsigned retry_delay = 2000;
        uint32_t call_generation = 0, offer_generation = 0;
        desktop_thing_http_cancel_with(network_stopping, network);
        bool reconnect;
        do {
            const bool opened = desktop_thing_session_open(&session, network->endpoint, &port);
            if (opened) {
                session.core.runtime.generation = call_generation;
                session.core.runtime.pending_generation = offer_generation;
            }
            bool stopping = false;
            while (opened) {
                SDL_LockMutex(network->lock);
                stopping = network->stopping;
                const bool capture = network->capture, playback = network->playback;
                const desktop_audio_settings_t audio_cfg = network->audio_settings;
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
                desktop_thing_session_audio_settings(&session, &audio_cfg);
                xiaotai_device_core_audio(&session.core, capture, playback, now);
                xiaotai_device_ai_audio(&session.ai, capture, playback, now);
                if (has_intent) {
                    switch (intent) {
                    case DESKTOP_NETWORK_ACCEPT:
                        if (session.core.runtime.owner == XIAOTAI_OWNER_AI)
                            desktop_thing_session_ai_stop(&session, session.core.runtime.generation, now);
                        xiaotai_device_core_accept(&session.core, generation, now);
                        break;
                    case DESKTOP_NETWORK_REJECT:
                        xiaotai_device_core_reject(&session.core, generation);
                        break;
                    case DESKTOP_NETWORK_HANGUP:
                        xiaotai_device_core_hangup(&session.core, generation, now);
                        break;
                    case DESKTOP_NETWORK_AI_START:
                        (void)desktop_thing_session_ai_start(&session, now);
                        break;
                    case DESKTOP_NETWORK_AI_STOP:
                        desktop_thing_session_ai_stop(&session,
                            generation ? generation : session.core.runtime.generation, now);
                        break;
                    case DESKTOP_NETWORK_REFRESH_CONTACTS:
                        (void)desktop_thing_session_refresh_contacts(&session);
                        break;
                    }
                }
                if (pairing != DESKTOP_PAIRING_NONE) desktop_thing_session_pairing(&session, pairing, now);
                desktop_tirtc_poll(rtc, &session, now);
                desktop_thing_session_poll(&session, now, wall);
                if (session.binding.state == XIAOTAI_BINDING_FAILED) break;
                publish_view(network, &session, wall);
                if (session.binding.state == XIAOTAI_BINDING_ONLINE) retry_delay = 2000;
                SDL_Delay(5);
            }
            call_generation = session.core.runtime.generation;
            offer_generation = session.core.runtime.pending_generation;
            const bool storage_blocked = !opened && session.error == DESKTOP_BINDING_STORAGE;
            reconnect = !stopping && !network_stopping(network) && !storage_blocked;
            if (reconnect || storage_blocked) failed(network, session.error, reconnect, false);
            desktop_thing_session_close(&session, (uint32_t)SDL_GetTicks());
            reconnect = reconnect && wait_for_retry(network, retry_delay);
            if (retry_delay < 16000) retry_delay *= 2;
        } while (reconnect);
        desktop_tirtc_destroy(rtc);
    } else {
        failed(network, DESKTOP_BINDING_NO_ERROR, false, curl_ready && mqtt_ready);
    }
    if (mqtt_ready) mosquitto_lib_cleanup();
    if (curl_ready) curl_global_cleanup();
    return 0;
}

desktop_network_t *desktop_network_open(const char *endpoint, const char *library)
{
    if (!endpoint || !*endpoint || !library || !*library) return NULL;
    desktop_network_t *network = SDL_calloc(1, sizeof(*network));
    if (!network) return NULL;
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
    if (network->lock) SDL_DestroyMutex(network->lock);
    SDL_free(network);
}
