// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"

/* Private backend integration. Embed mqtt_stop_t FIRST in the opaque client.
 * The same short-lived lock guards admission, lifecycle and ticket state.
 * ops->lock must use a blocking mutex allowing task switches: submission
 * may sleep while locked. Never disable interrupts or use a busy spinlock.
 * cleanup enters and returns locked, dropping the lock for any blocking I/O
 * or drain. It may set retry_safe only when partial cleanup is repeatable.
 * unlock must not dereference the client after releasing the lock. */
typedef enum {
    MQTT_STOPPED, MQTT_STARTING, MQTT_STARTED, MQTT_STOPPING, MQTT_ISOLATED
} mqtt_phase_t;

typedef struct {
    void (*lock)(xiaotai_mqtt_t *);
    void (*unlock)(xiaotai_mqtt_t *);
    bool (*owner)(xiaotai_mqtt_t *);
    xiaotai_err_t (*cleanup)(xiaotai_mqtt_t *);
} mqtt_stop_ops_t;

typedef struct {
    const mqtt_stop_ops_t *ops;
    mqtt_phase_t phase;
    bool retry_safe;
    unsigned waiters;
    xiaotai_mqtt_stop_ticket_t ticket;
    xiaotai_events_t done;
} mqtt_stop_t;

xiaotai_err_t mqtt_stop_init(mqtt_stop_t *s, const mqtt_stop_ops_t *ops);
void mqtt_stop_deinit(mqtt_stop_t *s);
bool mqtt_stop_quiescent(const mqtt_stop_t *s);
bool mqtt_stop_forbidden(void);
