// SPDX-License-Identifier: MIT
#pragma once
/* Device presence over the port's MQTT client (L3).
 *
 * One client per presence. After every accepted connection it subscribes to
 * the signal topic (if any), publishes an online record (QoS 1) to the status
 * topic and emits XIAOTAI_EVENT_PRESENCE_CHANGED with value 1; when the
 * connection breaks it emits the same event with value 0 and the client
 * reconnects by itself. xiaotai_presence_heartbeat() asks the client task to
 * publish a heartbeat record (QoS 0) while connected and emit
 * XIAOTAI_EVENT_PRESENCE_HEARTBEAT; the caller paces it (a framework timer).
 * Every message on the signal topic is classified while it streams in
 * (xiaotai/signal_scan.h) and reported with XIAOTAI_EVENT_PRESENCE_SIGNAL;
 * its payload is not kept.
 *
 * Events go through the framework's queue (xiaotai_event_emit), so L2 sees
 * them on the owner task in order. Records are small JSON objects:
 *   {"type":"online","seq":N}   {"type":"heartbeat","seq":N}
 * Plain C11 over xiaotai/port/mqtt.h; no vendor header. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"
#include "xiaotai/port/mqtt.h"

#ifdef __cplusplus
extern "C" {
#endif

/* args.value: 1 online, 0 offline. Emitted only on a change. */
#define XIAOTAI_EVENT_PRESENCE_CHANGED "presence.changed"
/* args.value: the heartbeat's sequence number (from 1). */
#define XIAOTAI_EVENT_PRESENCE_HEARTBEAT "presence.heartbeat"
/* args.value: the message's size in bytes; args.text: "unbind" for an unbind
 * envelope, otherwise empty. Invalid envelopes are counted, not emitted. */
#define XIAOTAI_EVENT_PRESENCE_SIGNAL "presence.signal"

typedef struct {
    /* Passed to the MQTT client (copied). uri and client_id are required. */
    const char *uri;
    const char *client_id;
    const char *username;         /* may be NULL */
    const char *password;         /* may be NULL */
    uint16_t keepalive_s;         /* 0: the port's default */
    uint32_t reconnect_ms;        /* 0: the port's default */
    uint32_t task_stack_bytes;    /* 0: the port's default */
    /* Required: where online and heartbeat records go. Copied. */
    const char *status_topic;
    /* Optional: subscribed with QoS 1 after every connection. Copied. */
    const char *signal_topic;
} xiaotai_presence_config_t;

typedef struct {
    uint32_t online;              /* changes to online */
    uint32_t offline;             /* changes to offline */
    uint32_t heartbeats;          /* heartbeat records accepted by the client */
    uint32_t heartbeats_skipped;  /* asked while offline */
    uint32_t publish_failures;
    uint32_t subscribe_failures;  /* request failed or the broker refused */
    uint32_t signals;             /* valid envelopes reported */
    uint32_t signals_rejected;    /* invalid envelopes */
    uint32_t unbinds;
    uint32_t errors;              /* client ERROR events */
    uint32_t events_dropped;      /* the framework queue refused an event */
    bool connected;
} xiaotai_presence_stats_t;

typedef struct xiaotai_presence xiaotai_presence_t;

/* [any task] Allocates the presence and its (not yet started) client.
 * XIAOTAI_ERR_INVALID_ARG: a required field is missing or a topic is longer
 * than XIAOTAI_MQTT_TOPIC_MAX - 1. */
xiaotai_err_t xiaotai_presence_create(const xiaotai_presence_config_t *config, xiaotai_presence_t **out);
/* [any task, not the client task] Starts connecting. */
xiaotai_err_t xiaotai_presence_start(xiaotai_presence_t *presence);
/* [any task, not an interrupt] Queues one heartbeat to the client task.
 * XIAOTAI_ERR_INVALID_STATE when not started. */
xiaotai_err_t xiaotai_presence_heartbeat(xiaotai_presence_t *presence);
/* [any task, not the client task] Stops the client. If it was online,
 * emits XIAOTAI_EVENT_PRESENCE_CHANGED with value 0. */
xiaotai_err_t xiaotai_presence_stop(xiaotai_presence_t *presence);
/* [any task, not the client task] Stopped or never started; NULL is ignored. */
xiaotai_err_t xiaotai_presence_destroy(xiaotai_presence_t *presence);
/* [any] The presence's client, for its statistics or the host broker
 * (xiaotai_mqtt_host.h). Never start, stop or destroy it directly. */
xiaotai_mqtt_t *xiaotai_presence_client(xiaotai_presence_t *presence);
/* [any] Counters since create. */
void xiaotai_presence_stats(const xiaotai_presence_t *presence, xiaotai_presence_stats_t *stats);

#ifdef __cplusplus
}
#endif
