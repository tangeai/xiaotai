#ifndef XIAOTAI_DESKTOP_THING_SESSION_H
#define XIAOTAI_DESKTOP_THING_SESSION_H

#include "desktop_thing_identity.h"
#include "desktop_network.h"
#include "desktop_thing_mqtt.h"
#include "xiaotai_contacts.h"
#include "xiaotai_device_ai.h"
#include "xiaotai_device_binding.h"
#include "xiaotai_device_core.h"

typedef struct {
    xiaotai_device_call_port_t call;
    xiaotai_device_ai_port_t ai;
    bool (*await_device)(void *, uint32_t);
    bool (*connect_whip)(void *, uint32_t, const char *, const char *, bool room);
    bool (*room_connected)(void *);
    int (*room_send)(void *, uint32_t, const void *, uint32_t);
    void (*room_uplink)(void *, bool);
    void (*reject_voip)(void *, const char *);
    bool (*open)(void *context, const char *endpoint, const desktop_thing_identity_t *identity);
    void (*close)(void *context);
    void (*set_audio_settings)(void *context, const desktop_audio_settings_t *settings);
    void (*ai_stats)(void *context, uint32_t *tx_frames, uint32_t *rx_frames, uint32_t *columns);
} desktop_thing_rtc_port_t;

enum { DESKTOP_THING_MESSAGES = 8, DESKTOP_THING_MESSAGE_SIZE = 8193 };

typedef struct {
    uint32_t generation;
    char bytes[DESKTOP_THING_MESSAGE_SIZE];
} desktop_thing_message_t;

typedef struct desktop_thing_requests desktop_thing_requests_t;

typedef struct {
    desktop_thing_services_t services;
    desktop_thing_identity_t identity;
    desktop_thing_mqtt_t mqtt;
    desktop_thing_rtc_port_t rtc;
    xiaotai_device_binding_t binding;
    xiaotai_device_core_t core;
    xiaotai_device_ai_t ai;
    xiaotai_contacts_t contacts;
    xiaotai_room_t room;
    uint32_t now_ms;
    unsigned watch_count, watch_denied;
    unsigned wx_trace;
    int wx_result;
    bool room_error, dial_error;
    char *voip_reject;
    char cancelled_voip[XIAOTAI_CALL_ROOM_ID_SIZE];
    uint32_t cancelled_until;
    desktop_audio_settings_t audio_settings;
    desktop_thing_report_t report;
    char authorization[2048];
    desktop_thing_requests_t *requests;
    desktop_binding_error_t error;
    desktop_thing_message_t inbox[DESKTOP_THING_MESSAGES];
    unsigned inbox_head, inbox_count;
    uint32_t wall_seconds;
    uint32_t heartbeat_at, heartbeat_sequence, profile_at;
    bool profile_confirmed, reported_capture, reported_playback;
    bool contacts_loaded, contacts_loading, contacts_error, contacts_initial_requested;
    bool has_report, identity_revoked, rtc_open, rtc_ready, replay_grant, profile_pending, grant_saved;
} desktop_thing_session_t;

/* Session state and MQTT belong to the media/transport worker. Online HTTP
 * requests complete asynchronously and are consumed by the session poll. */
/* An explicit grant is scoped to the first open. Retry goes through storage. */
bool desktop_thing_session_open_authorized(desktop_thing_session_t *session, const char *discovery,
    const desktop_thing_rtc_port_t *rtc, const desktop_thing_identity_t *grant);
desktop_network_t *desktop_network_open_authorized(const char *endpoint, const char *library,
    const desktop_thing_identity_t *grant);
bool desktop_thing_session_open(desktop_thing_session_t *session, const char *discovery,
                                const desktop_thing_rtc_port_t *rtc);
void desktop_thing_session_poll(desktop_thing_session_t *session, uint32_t now_ms, uint32_t wall_seconds);
void desktop_thing_session_rtc_ready(desktop_thing_session_t *session, bool ready, uint32_t now_ms);
void desktop_thing_session_pairing(desktop_thing_session_t *session, desktop_pairing_action_t action, uint32_t now_ms);
void desktop_thing_session_audio_settings(desktop_thing_session_t *session,
                                          const desktop_audio_settings_t *settings);
bool desktop_thing_session_refresh_contacts(desktop_thing_session_t *session);
xiaotai_ai_reject_t desktop_thing_session_ai_start(desktop_thing_session_t *session, uint32_t now_ms);
void desktop_thing_session_ai_stop(desktop_thing_session_t *session, uint32_t generation, uint32_t now_ms);
bool desktop_thing_session_dial(desktop_thing_session_t *s, const xiaotai_contact_t *contact, uint32_t now);
bool desktop_thing_session_dial_media(desktop_thing_session_t *s, const xiaotai_contact_t *contact, uint32_t now, bool video);
void desktop_thing_session_close(desktop_thing_session_t *session, uint32_t now_ms);

#endif
