#ifndef XIAOTAI_DESKTOP_THING_SESSION_H
#define XIAOTAI_DESKTOP_THING_SESSION_H

#include "desktop_thing_identity.h"
#include "desktop_thing_mqtt.h"
#include "xiaotai_device_binding.h"
#include "xiaotai_device_core.h"

typedef struct {
    xiaotai_device_call_port_t call;
    bool (*open)(void *context, const char *endpoint, const desktop_thing_identity_t *identity);
    void (*close)(void *context);
} desktop_thing_rtc_port_t;

enum { DESKTOP_THING_MESSAGES = 8, DESKTOP_THING_MESSAGE_SIZE = 8193 };

typedef struct {
    uint32_t generation;
    char bytes[DESKTOP_THING_MESSAGE_SIZE];
} desktop_thing_message_t;

typedef struct {
    desktop_thing_services_t services;
    desktop_thing_identity_t identity;
    desktop_thing_mqtt_t mqtt;
    desktop_thing_rtc_port_t rtc;
    xiaotai_device_binding_t binding;
    xiaotai_device_core_t core;
    desktop_thing_report_t report;
    char authorization[2048];
    char rtc_peer[XIAOTAI_CALL_PEER_ID_SIZE], rtc_token[XIAOTAI_VOIP_TOKEN_SIZE];
    desktop_thing_message_t inbox[DESKTOP_THING_MESSAGES];
    unsigned inbox_head, inbox_count;
    uint32_t call_info_generation;
    uint32_t heartbeat_at, heartbeat_sequence, profile_at;
    bool profile_confirmed, reported_capture, reported_playback;
    bool has_report, identity_revoked, rtc_open, rtc_ready;
} desktop_thing_session_t;

/* Runs on a worker that owns the session, including the synchronous HTTP and
 * MQTT ports. The UI sends intents and reads copies of the view fields. */
bool desktop_thing_session_open(desktop_thing_session_t *session, const char *discovery,
                                const desktop_thing_rtc_port_t *rtc);
void desktop_thing_session_poll(desktop_thing_session_t *session, uint32_t now_ms, uint32_t wall_seconds);
void desktop_thing_session_rtc_ready(desktop_thing_session_t *session, bool ready, uint32_t now_ms);
void desktop_thing_session_close(desktop_thing_session_t *session, uint32_t now_ms);

#endif
