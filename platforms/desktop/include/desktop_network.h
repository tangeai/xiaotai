#ifndef XIAOTAI_DESKTOP_NETWORK_H
#define XIAOTAI_DESKTOP_NETWORK_H

#include "xiaotai_ai_view.h"
#include "xiaotai_contacts.h"
#include "xiaotai_device_ai.h"
#include "xiaotai_device_binding.h"
#include "xiaotai_runtime.h"

typedef struct desktop_network desktop_network_t;

typedef enum {
    DESKTOP_BINDING_NO_ERROR, DESKTOP_BINDING_NETWORK, DESKTOP_BINDING_EXPIRED,
    DESKTOP_BINDING_STORAGE, DESKTOP_BINDING_GRANT_INTERRUPTED
} desktop_binding_error_t;

typedef struct {
    uint8_t volume;
    uint8_t mic_sensitivity;
    bool speaker_muted;
    bool mic_muted;
} desktop_audio_settings_t;

typedef struct {
    xiaotai_device_binding_state_t binding;
    xiaotai_session_owner_t owner;
    xiaotai_runtime_state_t call;
    uint32_t code_remaining, offer_generation, call_generation;
    char code[7], caller[65], device_id[65];
    desktop_binding_error_t error;
    bool audio_available, retrying, pairing_pending, sdk_missing;
    bool rtc_ready, mqtt_ready;
    /* AI voice chat live view */
    xiaotai_ai_ui_phase_t ai_phase;
    char ai_emotion[16];
    bool ai_emotion_tag_present;
    char ai_caption[256];
    bool ai_draining;
    xiaotai_ai_reject_t ai_reject;
    xiaotai_ai_end_reason_t ai_end_reason;
    uint32_t ai_tx_frames, ai_rx_frames;
    /* Real contacts snapshot */
    xiaotai_contacts_t contacts;
    bool contacts_loaded, contacts_loading, contacts_error;
} desktop_network_view_t;

typedef enum {
    DESKTOP_NETWORK_ACCEPT,
    DESKTOP_NETWORK_REJECT,
    DESKTOP_NETWORK_HANGUP,
    DESKTOP_NETWORK_AI_START,
    DESKTOP_NETWORK_AI_STOP,
    DESKTOP_NETWORK_REFRESH_CONTACTS,
} desktop_network_intent_t;

typedef enum {
    DESKTOP_PAIRING_NONE, DESKTOP_PAIRING_RETRY, DESKTOP_PAIRING_USER_CONFIRMED,
} desktop_pairing_action_t;

desktop_network_t *desktop_network_open(const char *endpoint, const char *sdk_library);
bool desktop_network_preflight(const char *endpoint, const char *sdk_library);
bool desktop_network_find_sdk(char *out, size_t capacity);
desktop_network_view_t desktop_network_view(desktop_network_t *network);
void desktop_network_audio(desktop_network_t *network, bool capture, bool playback);
void desktop_network_settings(desktop_network_t *network, const desktop_audio_settings_t *settings);
void desktop_network_intent(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation);
void desktop_network_action(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation);
void desktop_network_pairing(desktop_network_t *network, desktop_pairing_action_t action);
void desktop_network_close(desktop_network_t *network);

#endif
