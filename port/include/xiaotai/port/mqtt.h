// SPDX-License-Identifier: MIT
#pragma once
/* MQTT port: an MQTT 3.1.1 client with selectable reconnection.
 *
 * The port owns the connection, the keep-alive, the reconnect timer and the
 * client's task. What is subscribed, when a subscription counts as ready, how
 * incoming messages are reassembled and acknowledged, and every deadline stay
 * above the port: the port reports the protocol facts those decisions need
 * (SUBACK return codes, PUBACK packet identifiers, message fragments).
 *
 * Every event is delivered on the client's owner task, one at a time. That task
 * has an internal-RAM stack because it runs while flash writes are in progress;
 * its handler must return quickly: copy, queue, count. It must not block on
 * storage, audio or the network, and must not log on a path that runs per
 * message. xiaotai_mqtt_wake lets another task have a deadline evaluated on the
 * owner task, so state touched by the handler needs no lock. The ESP stock
 * backend copies borrowed native events into a bounded mailbox before delivery.
 * The optional overlay delivers on the native MQTT task. Mailbox saturation
 * reports a protocol error, not a synthetic acknowledgment.
 *
 * mqtts:// is verified against the platform's certificate store.
 *
 * Memory over a client's life. Products that release the connection while
 * memory is short (a call that needs the internal RAM, a start-up step) run
 * create -> start -> stop -> destroy again and again, so what each step holds
 * is part of the contract:
 *
 *   create   the client object and the copies of the configuration's strings
 *            (internal RAM), the receive and transmit packet buffers
 *            (rx_buffer_bytes, tx_buffer_bytes), the outbox bookkeeping. The
 *            stock ESP backend also reserves bounded callback copy slots.
 *            When payloads are allocated on demand, the slots stay bounded;
 *            each DATA copy is owned until its handler returns, and failure
 *            is reported in order as a protocol gap.
 *   start    adds the client's task stack (task_stack_bytes, internal RAM)
 *            and, on stock ESP only, a second stack (event_stack_bytes,
 *            defaulting to task_stack_bytes) for the serial owner.
 *            Every connection attempt adds the socket and, for
 *            mqtts://, the TLS session with its record buffers.
 *   stop OK  closes the connection: the socket and the TLS session with its
 *            buffers are released before it returns. Ends the task; its stack
 *            is returned when the platform reaps the ended task (on FreeRTOS
 *            the idle task, the next time it runs), not necessarily before
 *            stop returns. Keeps the client object, the string copies, the
 *            packet buffers and empty outbox bookkeeping. Discards queued
 *            publishes, including QoS 1 messages still awaiting PUBACK; a later
 *            start does not replay them. Automatic reconnect while started
 *            retains pending publishes; successful stop ends that lifetime.
 *   async    port/common supplies request_stop and wait_stopped for all chips
 *            using the synchronous stop primitive. Budget a shared bounded
 *            cleanup executor (including its stack and queue), never a task
 *            or stack per client. Charge persistent executor storage once at
 *            first use. Release each job slot on completion; keep the result
 *            in bounded client storage, independent of waiter count.
 *   destroy  releases everything create allocated and wipes port-owned string
 *            copies. The stock library controls erasure of its own copies.
 *
 * Cycle guarantee: once the first create -> start -> (connect) -> stop ->
 * destroy has run (it may leave one-time state the platform keeps for good:
 * the shared executor and lazy TLS and socket tables), every
 * further identical cycle returns all internal RAM it took. Measured after the
 * ended task was reaped and once no closed connection is waiting out its TCP
 * close timer (the platform keeps one small control block per connection the
 * device closed, for up to twice the stack's maximum segment lifetime; that
 * is the socket layer's and not counted), the free internal RAM after cycle
 * n + 1 equals that after cycle n for n >= 1, and the largest free internal
 * block is not smaller. Verify both stop paths with host allocation
 * counts and 10 on-board cycles each. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_mqtt xiaotai_mqtt_t;

/* MQTT interface family SemVer. Describes the header, not backend support. */
#define XIAOTAI_MQTT_API_VERSION_MAJOR 1U
#define XIAOTAI_MQTT_API_VERSION_MINOR 0U
#define XIAOTAI_MQTT_API_VERSION_PATCH 0U

/* Topics of one SUBSCRIBE request. */
#define XIAOTAI_MQTT_SUBSCRIBE_MAX 4U
/* Longest topic the port keeps for an incoming message, without terminator. */
#define XIAOTAI_MQTT_TOPIC_MAX 160U
/* SUBACK return code for a refused topic; 0, 1 and 2 are the granted QoS. */
#define XIAOTAI_MQTT_REFUSED 0x80U

typedef enum {
    /* The broker accepted the connection. Subscriptions are gone after every
     * reconnect: subscribe again. */
    XIAOTAI_MQTT_CONNECTED = 0,
    /* The connection closed or broke. Retry follows the selected mode. */
    XIAOTAI_MQTT_DISCONNECTED,
    /* SUBACK: message_id of the request, one return code per topic. */
    XIAOTAI_MQTT_SUBSCRIBED,
    /* PUBACK for a QoS 1 publish: message_id. */
    XIAOTAI_MQTT_PUBLISHED,
    /* One fragment of an incoming message. */
    XIAOTAI_MQTT_DATA,
    /* A failure or refusal. Recovery depends on the selected mode. */
    XIAOTAI_MQTT_ERROR,
    /* One batch of accepted wakes. */
    XIAOTAI_MQTT_WAKE,
} xiaotai_mqtt_event_kind_t;

typedef enum {
    XIAOTAI_MQTT_ERROR_NONE = 0,
    XIAOTAI_MQTT_ERROR_TRANSPORT,   /* resolve, connect, read or write; detail: socket errno */
    XIAOTAI_MQTT_ERROR_TLS,         /* handshake or certificate; detail: TLS code */
    XIAOTAI_MQTT_ERROR_REFUSED,     /* CONNACK refused; detail: the CONNACK return code */
    XIAOTAI_MQTT_ERROR_PROTOCOL,    /* malformed or unexpected packet */
} xiaotai_mqtt_error_t;

/* Valid during the handler call only; copy what must outlive it. */
typedef struct {
    xiaotai_mqtt_event_kind_t kind;

    /* SUBSCRIBED, PUBLISHED, DATA (QoS 1 and 2): packet identifier. Identifiers
     * may repeat within one connection: match them against the request that is
     * outstanding, not against history. On a protocol ERROR a positive ID
     * identifies a malformed SUBACK observed by the port; other errors have ID 0. */
    int32_t message_id;

    /* SUBSCRIBED: return codes in the order of the request's topics. */
    const uint8_t *granted;
    size_t granted_count;

    /* DATA. A message arrives as one or more fragments with increasing offset;
     * offset + size == total on the last one. topic is present and identical on
     * every fragment of a message and is not terminated. A fragment may be
     * empty (size 0). Fragments of different messages are never interleaved. */
    const char *topic;
    size_t topic_size;
    const uint8_t *data;
    size_t size;
    size_t offset;
    size_t total;
    uint8_t qos;
    bool retained;
    bool duplicate;

    /* ERROR. */
    xiaotai_mqtt_error_t error;
    int32_t detail;
} xiaotai_mqtt_event_t;

typedef void (*xiaotai_mqtt_handler_t)(void *ctx, const xiaotai_mqtt_event_t *event);

typedef struct {
    /* mqtt://host[:port] or mqtts://host[:port]. */
    const char *uri;
    const char *client_id;
    const char *username;         /* may be NULL */
    const char *password;         /* may be NULL */
    uint16_t keepalive_s;         /* 0: the port's default (60) */
    uint32_t reconnect_ms;        /* 0 selects 3000 ms; otherwise 1..2147483647 ms */
    /* Packet buffers; 0: the port's default. An incoming message longer than
     * the receive buffer arrives as several fragments. */
    uint16_t rx_buffer_bytes;
    uint16_t tx_buffer_bytes;
    /* Most bytes queued for sending (queued publishes, QoS 1 awaiting PUBACK);
     * 0: the port's default. See publish for rejection guarantees. */
    uint32_t outbox_limit_bytes;
    /* Stack of the client's task; 0: the port's default. Always internal RAM. */
    uint32_t task_stack_bytes;
    xiaotai_mqtt_handler_t handler;
    void *ctx;
    /* Stock ESP serial owner only, in internal RAM. Zero inherits
     * task_stack_bytes; otherwise 2560..16384 bytes. */
    uint32_t event_stack_bytes;
} xiaotai_mqtt_config_t;

typedef enum {
    /* Retry after reconnect_ms on initial failure and after disconnection. */
    XIAOTAI_MQTT_RECONNECT_AUTO = 0,
    /* At most one initial dial per start. After failure or disconnect stay
     * STARTED offline, freeze pending items and never retransmit or redial
     * (even on wake). Only successful stop clears the outbox for a new start. */
    XIAOTAI_MQTT_RECONNECT_DISABLED,
} xiaotai_mqtt_reconnect_t;

typedef struct {
    size_t struct_size; /* sizeof(xiaotai_mqtt_create_options_t) */
    xiaotai_mqtt_reconnect_t reconnect;
} xiaotai_mqtt_create_options_t;

/* Both creates run on a task that may block. On success return XIAOTAI_OK
 * with a STOPPED client. Copy config strings and option values during the
 * call; the caller may then wipe its strings. ctx remains caller-owned.
 * Clear a non-NULL output before validation; leave it NULL on any failure.
 * XIAOTAI_ERR_INVALID_ARG: NULL config or output, missing uri, client_id or
 * handler, invalid mqtt:// or mqtts:// URI or other scheme, reconnect_ms
 * above 2147483647 (even if disabled). create_with_options also rejects NULL
 * options, zero, smaller or larger struct_size (check before reading mode),
 * and unknown mode with INVALID_ARG. Legacy create selects AUTO.
 * XIAOTAI_ERR_NOT_SUPPORTED: unavailable TLS requested or selected mode
 * unsupported. Never silently substitute AUTO. XIAOTAI_ERR_NO_MEM: allocation
 * failed. The selected mode is fixed for the client's lifetime. */
xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **client);
xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *config,
                                               const xiaotai_mqtt_create_options_t *options,
                                               xiaotai_mqtt_t **client);

/* Lifecycle calls below require a task outside the owner, handler and cleanup
 * executor, never an interrupt. Blocking calls require a task that can wait
 * without holding resources needed by the client. NULL client: INVALID_ARG
 * except destroy. Forbidden task or state: XIAOTAI_ERR_INVALID_STATE.
 *
 * Start only from quiescent STOPPED with no waiters. Enter STARTING, then
 * commit STARTED with owner ready before returning XIAOTAI_OK. This begins
 * a new generation, independent of broker acceptance. */
xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *client);

/* Both stop paths share one exclusive claim per client. From STARTED commit
 * STOPPING and close admission to publish, subscribe, wake and new callbacks
 * atomically. Drain admitted operations and callbacks, silence event sources,
 * end client tasks, discard pending events and all outbox entries, and release
 * socket and TLS before reporting STOPPED. No callback until a new start.
 * Synchronous stop blocks without a hard deadline; XIAOTAI_OK means STOPPED
 * (also a no-op if already STOPPED). Reject STARTING and STOPPING, including
 * races with a submitted job. Never run two stops for one client.
 *
 * XIAOTAI_FAIL from cleanup leaves state uncertain. Keep client and ctx alive
 * and isolated with admission closed. No restart or destroy. Only retry stop
 * after the previous attempt has exited, all waiters have left and the backend
 * can prove exclusive ownership of valid remaining resources and safe repeat
 * of partial cleanup. Otherwise reject retry with INVALID_STATE and retain
 * isolation. Never force teardown. */
xiaotai_err_t xiaotai_mqtt_stop(xiaotai_mqtt_t *client);

/* Opaque copyable value, unique across instances (including address reuse)
 * and stop attempts within this process. Zero is invalid. Never recycle on
 * overflow. A ticket does not keep the client alive. */
typedef uint64_t xiaotai_mqtt_stop_ticket_t;

/* Submit without waiting for cleanup. Only STARTED or a safe retry as above.
 * Reject STOPPED, STARTING and STOPPING with INVALID_STATE. NULL ticket
 * output: INVALID_ARG. Clear a supplied output first. Reserve resources
 * before committing STOPPING; on executor/queue or ticket exhaustion return
 * XIAOTAI_ERR_NO_MEM. Rejection leaves lifecycle and prior ticket unchanged.
 * XIAOTAI_OK gives a nonzero ticket for this accepted attempt only; observe
 * completion with wait_stopped. */
xiaotai_err_t xiaotai_mqtt_request_stop(xiaotai_mqtt_t *client,
                                        xiaotai_mqtt_stop_ticket_t *ticket);

/* Wait for this client's submitted attempt, including after completion.
 * Zero ticket: INVALID_ARG. Foreign or stale ticket: INVALID_STATE. Multiple
 * concurrent and repeated waits share the same terminal XIAOTAI_OK or
 * XIAOTAI_FAIL without consuming it. Invalidate on entry to STARTING, on
 * accepted retry (either path), or destroy. Serialize those transitions with
 * waiter admission; never invalidate under a waiter.
 * timeout_ms is a finite monotonic wait budget (zero polls). If still pending
 * at expiry, XIAOTAI_ERR_TIMEOUT ends only this wait. Keep client, ctx and
 * ticket for another wait. No cancellation, forced release or deadline on
 * underlying cleanup. */
xiaotai_err_t xiaotai_mqtt_wait_stopped(xiaotai_mqtt_t *client,
                                        xiaotai_mqtt_stop_ticket_t ticket, uint32_t timeout_ms);

/* Only the sole owner may destroy, after preventing new borrows and joining
 * every borrower and waiter. Require quiescent STOPPED; INVALID_STATE leaves
 * ownership with caller. On success wipe port-owned credential copies and
 * free client storage. NULL is accepted. */
xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *client);

typedef struct {
    const char *topic;
    uint8_t qos;     /* 0..2 requested */
} xiaotai_mqtt_topic_t;

/* [any, including the handler] Sends one SUBSCRIBE packet for count topics
 * (1..XIAOTAI_MQTT_SUBSCRIBE_MAX). *message_id identifies the SUBACK.
 * XIAOTAI_ERR_INVALID_STATE when not connected; XIAOTAI_FAIL when the packet
 * could not be written. Success means sent, not acknowledged. */
xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *client, const xiaotai_mqtt_topic_t *topics,
                                     size_t count, int32_t *message_id);

typedef enum {
    /* Attempt the write on the calling task. From the handler
     * this delays every other event by the write. */
    XIAOTAI_MQTT_SEND_NOW = 0,
    /* Copy the packet to the outbox; the client task sends it. Stock esp-mqtt
     * may wait for its native API lock but does not send on the caller. */
    XIAOTAI_MQTT_SEND_QUEUED,
} xiaotai_mqtt_send_t;

/* [any task, including the handler] Borrow topic and data until return;
 * copy whatever must survive. For NOW and QUEUED at both QoS levels, clear
 * optional *message_id before validation and leave zero on failure.
 * XIAOTAI_OK means accepted only. QoS 0 returns zero and has no PUBLISHED.
 * QoS 1 returns a positive identifier matching PUBLISHED if PUBACK arrives;
 * delivery and acknowledgment are not guaranteed.
 *
 * Only proven rejection permits XIAOTAI_ERR_INVALID_ARG (bad client, topic,
 * payload, size, mode or QoS), XIAOTAI_ERR_INVALID_STATE (closed admission or
 * offline at entry) or XIAOTAI_ERR_NO_MEM (capacity/allocation). For this
 * call: no enqueue, send, retransmission or corresponding acknowledgment.
 * Host and local preflight may establish rejection directly.
 *
 * ESP native -2 qualifies for NO_MEM only with espressif/mqtt pinned to
 * 1.1.0, build-time checks of resolved version and all configuration affecting
 * outbox and return paths, and verified linkage of the default outbox proving
 * rejection for this path. Unverified -2, native -1 and any other unproven
 * negative result mean XIAOTAI_FAIL: delivery unknown, even with a zero
 * output. A QoS 1 NOW failure may leave a retransmittable item. Never infer
 * rejection from a disconnect observed after admission. */
xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *client, const char *topic, const void *data,
                                   size_t size, uint8_t qos, xiaotai_mqtt_send_t send,
                                   int32_t *message_id);

/* [any task, never an interrupt] NULL: XIAOTAI_ERR_INVALID_ARG. Accept
 * only after STARTED commits with owner ready, including while offline.
 * Otherwise (including STARTING, STOPPING, never started or stopped) return
 * XIAOTAI_ERR_INVALID_STATE. XIAOTAI_OK queues or joins a pending batch in
 * this generation. Dequeue closes the batch; later calls form another.
 * Deliver at least one WAKE per batch unless STOPPING cancels it before
 * callback admission. Drain admitted callbacks; never carry wakes across
 * generations. Wake never triggers a connection attempt. */
xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *client);

typedef struct {
    uint32_t connects;        /* accepted connections */
    uint32_t disconnects;
    uint32_t errors;
    uint32_t messages;        /* complete incoming messages */
    uint32_t fragments;
    uint32_t published;
    uint32_t publish_failures;
    uint32_t outbox_full;
    bool connected;
} xiaotai_mqtt_stats_t;

/* [any] Counters of one client since it was created. */
void xiaotai_mqtt_stats(xiaotai_mqtt_t *client, xiaotai_mqtt_stats_t *stats);

#ifdef __cplusplus
}
#endif
