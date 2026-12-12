#ifndef XIAOTAI_DEVICE_AI_H
#define XIAOTAI_DEVICE_AI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai_ai_protocol.h"
#include "xiaotai_ai_view.h"
#include "xiaotai_contacts.h"
#include "xiaotai_runtime.h"

/* Product AI session controller sharing the single xiaotai_runtime_t slot. */
typedef enum {
    XIAOTAI_AI_REJECT_NONE = 0,
    XIAOTAI_AI_REJECT_OFFLINE,
    XIAOTAI_AI_REJECT_MIC_MUTED,
    XIAOTAI_AI_REJECT_NO_AUDIO,
    XIAOTAI_AI_REJECT_BUSY,
    XIAOTAI_AI_REJECT_PORT_FAILED,
} xiaotai_ai_reject_t;

typedef enum {
    XIAOTAI_AI_END_REASON_NONE = 0,
    XIAOTAI_AI_END_LOCAL,
    XIAOTAI_AI_END_REMOTE_NORMAL,
    XIAOTAI_AI_END_REMOTE_ERROR,
    XIAOTAI_AI_END_REJECTED,
    XIAOTAI_AI_END_TIMEOUT,
    XIAOTAI_AI_END_OFFLINE,
    XIAOTAI_AI_END_MEDIA_UNAVAILABLE,
} xiaotai_ai_end_reason_t;

typedef struct {
    void *context;
    bool (*request_token)(void *context, uint32_t generation);
    bool (*connect_whip)(void *context, uint32_t generation,
                         const char *peer_id, const char *token);
    bool (*prepare_media)(void *context, uint32_t generation);
    bool (*send_command)(void *context, uint32_t generation,
                         const char *json, size_t length);
    bool (*start_uplink)(void *context, uint32_t generation);
    void (*stop_uplink)(void *context, uint32_t generation);
    void (*set_playback_end)(void *context, uint32_t generation, bool ended);
    void (*begin_round)(void *context, uint32_t generation);
    bool (*playback_drained)(void *context, uint32_t generation);
    void (*close_ai)(void *context, uint32_t generation, bool immediate);
    bool (*can_dial)(void *context, const xiaotai_contact_t *contact);
    void (*dial)(void *context, const xiaotai_contact_t *contact, bool video, uint32_t now);
} xiaotai_device_ai_port_t;

typedef struct {
    xiaotai_runtime_t *runtime;
    xiaotai_device_ai_port_t port;
    xiaotai_ai_view_t view;
    xiaotai_ai_end_drain_t end_drain;
    char device_id[65];
    char role_id[65];
    char request_id[24];
    bool online;
    bool mic_muted;
    bool capture_available;
    bool playback_available;
    bool token_requested;
    bool whip_requested;
    bool transport_ready;
    bool media_started;
    bool remote_draining;
    uint32_t remote_drain_deadline_ms;
    xiaotai_ai_reject_t last_reject;
    xiaotai_ai_end_reason_t last_end_reason;
} xiaotai_device_ai_t;

void xiaotai_device_ai_init(xiaotai_device_ai_t *ai,
                            xiaotai_runtime_t *runtime,
                            const xiaotai_device_ai_port_t *port);
void xiaotai_device_ai_set_device_id(xiaotai_device_ai_t *ai,
                                     const char *device_id);
void xiaotai_device_ai_online(xiaotai_device_ai_t *ai, bool online,
                              uint32_t now_ms);
void xiaotai_device_ai_set_mic_muted(xiaotai_device_ai_t *ai, bool muted);
void xiaotai_device_ai_audio(xiaotai_device_ai_t *ai, bool capture,
                             bool playback, uint32_t now_ms);

xiaotai_ai_reject_t xiaotai_device_ai_start(xiaotai_device_ai_t *ai,
                                            uint32_t now_ms);
void xiaotai_device_ai_token(xiaotai_device_ai_t *ai, uint32_t generation,
                             const char *peer_id, const char *token,
                             const char *role_id, uint32_t now_ms);
void xiaotai_device_ai_connected(xiaotai_device_ai_t *ai, uint32_t generation,
                                 bool ok, uint32_t now_ms);
void xiaotai_device_ai_command(xiaotai_device_ai_t *ai, uint32_t generation,
                               const char *json, size_t length,
                               const xiaotai_contacts_t *contacts,
                               uint32_t now_ms);
void xiaotai_device_ai_stop(xiaotai_device_ai_t *ai, uint32_t generation,
                            uint32_t now_ms);
void xiaotai_device_ai_closed(xiaotai_device_ai_t *ai, uint32_t generation,
                              bool error, uint32_t now_ms);
void xiaotai_device_ai_tick(xiaotai_device_ai_t *ai, uint32_t now_ms);

#endif
