#ifndef XIAOTAI_DESKTOP_NETWORK_H
#define XIAOTAI_DESKTOP_NETWORK_H

#include "xiaotai_ai_view.h"
#include "xiaotai_contacts.h"
#include "xiaotai_device_ai.h"
#include "xiaotai_device_binding.h"
#include "xiaotai_runtime.h"
#include "xiaotai_room.h"

typedef struct desktop_network desktop_network_t;

// Only stage bits enter the view model. Do not expose the room, peer, token or MQTT body.
enum {
    WX_DIAL = 1, WX_HTTP_OK = 2, WX_PUSH = 4, WX_MATCHED = 8,
    WX_WHIP_READY = 16, WX_ACCEPT = 32, WX_MEDIA = 64, WX_TIMEOUT = 128,
    WX_INVALID = 256, WX_MISMATCH = 512, WX_OVERSIZE = 1024, WX_VIDEO = 2048
};

typedef enum {
    DESKTOP_BINDING_NO_ERROR, DESKTOP_BINDING_NETWORK, DESKTOP_BINDING_EXPIRED,
    DESKTOP_BINDING_STORAGE, DESKTOP_BINDING_GRANT_INTERRUPTED, DESKTOP_BINDING_PROFILE
} desktop_binding_error_t;

typedef struct {
    uint8_t volume;
    uint8_t mic_sensitivity;
    bool speaker_muted;
    bool mic_muted;
    bool allow_watch;
} desktop_audio_settings_t;

typedef struct {
    xiaotai_device_binding_state_t binding;
    xiaotai_session_owner_t owner;
    xiaotai_runtime_state_t call;
    uint8_t visit_role, visit_rx[14];
    uint32_t code_remaining, offer_generation, call_generation;
    char code[7], caller[65], device_id[65];
    desktop_binding_error_t error;
    bool audio_available, retrying, pairing_pending, sdk_missing;
    bool rtc_ready, mqtt_ready;
    /* AI voice chat live view */
    xiaotai_ai_ui_phase_t ai_phase;
    char ai_emotion[16];
    bool ai_emotion_tag_present;
    xiaotai_ai_view_t ai_view;
    bool ai_draining;
    xiaotai_ai_reject_t ai_reject;
    xiaotai_ai_end_reason_t ai_end_reason;
    uint32_t ai_tx_frames, ai_rx_frames, ai_columns;
    /* Real contacts snapshot */
    xiaotai_contacts_t contacts;
    xiaotai_room_snapshot_t room;
    unsigned watch_count, watch_denied;
    unsigned wx_trace;
    int wx_result;
    bool video, wechat, room_error, dial_error;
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
bool desktop_network_discovery_preflight(const char *endpoint);
bool desktop_network_preflight(const char *endpoint, const char *sdk_library);
bool desktop_network_find_sdk(char *out, size_t capacity);
desktop_network_view_t desktop_network_view(desktop_network_t *network);
void desktop_network_audio(desktop_network_t *network, bool capture, bool playback);
void desktop_network_settings(desktop_network_t *network, const desktop_audio_settings_t *settings);
void desktop_network_intent(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation);
void desktop_network_action(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation);
void desktop_network_pairing(desktop_network_t *network, desktop_pairing_action_t action);
bool desktop_network_dial(desktop_network_t *network, const xiaotai_contact_t *contact);
void desktop_network_visit(desktop_network_t *network, uint32_t generation, const uint8_t packet[14]);
bool desktop_network_dial_media(desktop_network_t *network, const xiaotai_contact_t *contact, bool video);
bool desktop_network_room(desktop_network_t *network, xiaotai_room_action_t action,
                          const char *code, const char *password);
void desktop_network_close(desktop_network_t *network);

#endif
