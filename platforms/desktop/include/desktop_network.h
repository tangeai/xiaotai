#ifndef XIAOTAI_DESKTOP_NETWORK_H
#define XIAOTAI_DESKTOP_NETWORK_H

#include "xiaotai_device_binding.h"
#include "xiaotai_runtime.h"

typedef struct desktop_network desktop_network_t;

typedef enum {
    DESKTOP_BINDING_NO_ERROR, DESKTOP_BINDING_NETWORK, DESKTOP_BINDING_EXPIRED,
    DESKTOP_BINDING_STORAGE, DESKTOP_BINDING_GRANT_INTERRUPTED
} desktop_binding_error_t;

typedef struct {
    xiaotai_device_binding_state_t binding;
    xiaotai_runtime_state_t call;
    uint32_t code_remaining, offer_generation, call_generation;
    char code[7], caller[65];
    desktop_binding_error_t error;
    bool audio_available, retrying, pairing_pending;
} desktop_network_view_t;

typedef enum {
    DESKTOP_NETWORK_ACCEPT,
    DESKTOP_NETWORK_REJECT,
    DESKTOP_NETWORK_HANGUP,
} desktop_network_intent_t;

typedef enum {
    DESKTOP_PAIRING_NONE, DESKTOP_PAIRING_RETRY, DESKTOP_PAIRING_USER_CONFIRMED,
} desktop_pairing_action_t;

desktop_network_t *desktop_network_open(const char *endpoint, const char *sdk_library);
bool desktop_network_preflight(const char *endpoint, const char *sdk_library);
desktop_network_view_t desktop_network_view(desktop_network_t *network);
void desktop_network_audio(desktop_network_t *network, bool capture, bool playback);
void desktop_network_intent(desktop_network_t *network, desktop_network_intent_t intent, uint32_t generation);
void desktop_network_pairing(desktop_network_t *network, desktop_pairing_action_t action);
void desktop_network_close(desktop_network_t *network);

#endif
