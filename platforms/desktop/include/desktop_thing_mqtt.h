#ifndef XIAOTAI_DESKTOP_THING_MQTT_H
#define XIAOTAI_DESKTOP_THING_MQTT_H

#include "desktop_thing_http.h"

#include <stddef.h>
#include <stdint.h>

struct mosquitto;

typedef struct {
    struct mosquitto *client;
    uint32_t generation;
    char command[160], notify[160], ack[160], uplink[160];
    int subscription_ids[2], pending_subscriptions, acknowledgement_id, error;
    bool temporary, ready, acknowledged;
    void (*receive)(void *context, uint32_t generation, const char *payload, size_t size);
    void *context;
} desktop_thing_mqtt_t;

/* Called by one network loop. Receive callbacks may copy the message or
 * schedule work on that loop. They cannot destroy the client in the callback. */
bool desktop_thing_mqtt_open(desktop_thing_mqtt_t *mqtt, const desktop_thing_services_t *services,
    uint32_t generation, bool temporary, const char *identity, const char *token,
    void (*receive)(void *, uint32_t, const char *, size_t), void *context);
bool desktop_thing_mqtt_ack(desktop_thing_mqtt_t *mqtt);
bool desktop_thing_mqtt_heartbeat(desktop_thing_mqtt_t *mqtt, uint32_t sequence, uint32_t wall_seconds);
bool desktop_thing_mqtt_poll(desktop_thing_mqtt_t *mqtt, int timeout_ms);
void desktop_thing_mqtt_close(desktop_thing_mqtt_t *mqtt);

#endif
