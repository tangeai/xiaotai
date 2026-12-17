// SPDX-License-Identifier: MIT
/* Device presence over the port's MQTT client: include/xiaotai/presence.h. */
#include "xiaotai/presence.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/framework.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/signal_scan.h"

enum {
    ONLINE, OFFLINE, HEARTBEATS, SKIPPED, PUBLISH_FAILURES, SUBSCRIBE_FAILURES,
    SIGNALS, REJECTED, UNBINDS, ERRORS, DROPPED, COUNTERS
};

struct xiaotai_presence {
    xiaotai_mqtt_t *client;
    char status_topic[XIAOTAI_MQTT_TOPIC_MAX];
    char signal_topic[XIAOTAI_MQTT_TOPIC_MAX];
    atomic_bool online;
    atomic_uint_least32_t counters[COUNTERS];
    /* Client task only. */
    uint32_t heartbeat_seq, online_seq;
    int32_t subscribe_id;
    xiaotai_signal_scan_t scan;
    bool scanning;
};

static void count(xiaotai_presence_t *p, unsigned which) { atomic_fetch_add(&p->counters[which], 1U); }

static void emit(xiaotai_presence_t *p, const char *name, int32_t value, const char *text)
{
    xiaotai_args_t args = {.value = value};
    if (text) snprintf(args.text, sizeof(args.text), "%s", text);
    if (xiaotai_event_emit(name, &args, NULL, 0) != XIAOTAI_OK) count(p, DROPPED);
}

static bool copy_topic(char *out, const char *topic, bool required)
{
    if (!topic || !*topic) return !required;
    const size_t length = strlen(topic);
    if (length >= XIAOTAI_MQTT_TOPIC_MAX) return false;
    memcpy(out, topic, length + 1U);
    return true;
}

static void set_online(xiaotai_presence_t *p, bool online)
{
    if (atomic_exchange(&p->online, online) == online) return;
    count(p, online ? ONLINE : OFFLINE);
    emit(p, XIAOTAI_EVENT_PRESENCE_CHANGED, online ? 1 : 0, NULL);
}

static bool publish_record(xiaotai_presence_t *p, const char *type, uint32_t seq, uint8_t qos)
{
    char record[48];
    const int length = snprintf(record, sizeof(record), "{\"type\":\"%s\",\"seq\":%lu}", type,
                                (unsigned long)seq);
    if (length <= 0 || (size_t)length >= sizeof(record) ||
        xiaotai_mqtt_publish(p->client, p->status_topic, record, (size_t)length, qos, XIAOTAI_MQTT_SEND_QUEUED,
                             NULL) != XIAOTAI_OK) {
        count(p, PUBLISH_FAILURES);
        return false;
    }
    return true;
}

static void on_connected(xiaotai_presence_t *p)
{
    p->scanning = false;
    p->subscribe_id = -1;
    if (p->signal_topic[0]) {
        const xiaotai_mqtt_topic_t topic = {.topic = p->signal_topic, .qos = 1};
        if (xiaotai_mqtt_subscribe(p->client, &topic, 1, &p->subscribe_id) != XIAOTAI_OK) {
            p->subscribe_id = -1;
            count(p, SUBSCRIBE_FAILURES);
        }
    }
    (void)publish_record(p, "online", ++p->online_seq, 1);
    set_online(p, true);
}

static void on_subscribed(xiaotai_presence_t *p, const xiaotai_mqtt_event_t *event)
{
    if (event->message_id != p->subscribe_id) return;
    p->subscribe_id = -1;
    if (event->granted_count != 1 || event->granted[0] >= XIAOTAI_MQTT_REFUSED) count(p, SUBSCRIBE_FAILURES);
}

static void on_heartbeat(xiaotai_presence_t *p)
{
    if (!atomic_load(&p->online)) {
        count(p, SKIPPED);
        return;
    }
    const uint32_t seq = ++p->heartbeat_seq;
    if (!publish_record(p, "heartbeat", seq, 0)) return;
    count(p, HEARTBEATS);
    emit(p, XIAOTAI_EVENT_PRESENCE_HEARTBEAT, (int32_t)(seq & 0x7fffffffU), NULL);
}

static void on_data(xiaotai_presence_t *p, const xiaotai_mqtt_event_t *event)
{
    if (!p->signal_topic[0] || event->topic_size != strlen(p->signal_topic) ||
        memcmp(event->topic, p->signal_topic, event->topic_size) != 0)
        return;
    if (event->offset == 0) {
        memset(&p->scan, 0, sizeof(p->scan));
        p->scanning = true;
    }
    if (!p->scanning) return; /* joined in the middle of a message */
    xiaotai_signal_scan_feed(&p->scan, event->data, event->size);
    if (event->offset + event->size < event->total) return;
    p->scanning = false;
    if (!xiaotai_signal_scan_valid(&p->scan)) {
        count(p, REJECTED);
        return;
    }
    const bool unbind = xiaotai_signal_scan_unbind(&p->scan);
    count(p, SIGNALS);
    if (unbind) count(p, UNBINDS);
    emit(p, XIAOTAI_EVENT_PRESENCE_SIGNAL, event->total > INT32_MAX ? INT32_MAX : (int32_t)event->total,
         unbind ? "unbind" : NULL);
}

static void on_mqtt(void *ctx, const xiaotai_mqtt_event_t *event)
{
    xiaotai_presence_t *p = ctx;
    switch (event->kind) {
    case XIAOTAI_MQTT_CONNECTED: on_connected(p); break;
    case XIAOTAI_MQTT_DISCONNECTED:
        p->scanning = false;
        set_online(p, false);
        break;
    case XIAOTAI_MQTT_SUBSCRIBED: on_subscribed(p, event); break;
    case XIAOTAI_MQTT_DATA: on_data(p, event); break;
    case XIAOTAI_MQTT_WAKE: on_heartbeat(p); break;
    case XIAOTAI_MQTT_ERROR: count(p, ERRORS); break;
    default: break;
    }
}

xiaotai_err_t xiaotai_presence_create(const xiaotai_presence_config_t *config, xiaotai_presence_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!config || !config->uri || !config->client_id) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_presence_t *p = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*p));
    if (!p) return XIAOTAI_ERR_NO_MEM;
    if (!copy_topic(p->status_topic, config->status_topic, true) ||
        !copy_topic(p->signal_topic, config->signal_topic, false)) {
        xiaotai_mem_free(p);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    atomic_init(&p->online, false);
    for (unsigned i = 0; i < COUNTERS; ++i) atomic_init(&p->counters[i], 0U);
    p->subscribe_id = -1;
    const xiaotai_mqtt_config_t mqtt = {
        .uri = config->uri,
        .client_id = config->client_id,
        .username = config->username,
        .password = config->password,
        .keepalive_s = config->keepalive_s,
        .reconnect_ms = config->reconnect_ms,
        .task_stack_bytes = config->task_stack_bytes,
        .handler = on_mqtt,
        .ctx = p,
    };
    const xiaotai_err_t created = xiaotai_mqtt_create(&mqtt, &p->client);
    if (created != XIAOTAI_OK) {
        xiaotai_mem_free(p);
        return created;
    }
    *out = p;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_presence_start(xiaotai_presence_t *p)
{
    return p ? xiaotai_mqtt_start(p->client) : XIAOTAI_ERR_INVALID_ARG;
}

xiaotai_err_t xiaotai_presence_heartbeat(xiaotai_presence_t *p)
{
    return p ? xiaotai_mqtt_wake(p->client) : XIAOTAI_ERR_INVALID_ARG;
}

xiaotai_err_t xiaotai_presence_stop(xiaotai_presence_t *p)
{
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t stopped = xiaotai_mqtt_stop(p->client);
    if (stopped == XIAOTAI_OK) set_online(p, false);
    return stopped;
}

xiaotai_err_t xiaotai_presence_destroy(xiaotai_presence_t *p)
{
    if (!p) return XIAOTAI_OK;
    const xiaotai_err_t destroyed = xiaotai_mqtt_destroy(p->client);
    if (destroyed != XIAOTAI_OK) return destroyed;
    xiaotai_mem_free(p);
    return XIAOTAI_OK;
}

xiaotai_mqtt_t *xiaotai_presence_client(xiaotai_presence_t *p) { return p ? p->client : NULL; }

void xiaotai_presence_stats(const xiaotai_presence_t *p, xiaotai_presence_stats_t *stats)
{
    if (!stats) return;
    memset(stats, 0, sizeof(*stats));
    if (!p) return;
    xiaotai_presence_t *q = (xiaotai_presence_t *)p;
    stats->online = atomic_load(&q->counters[ONLINE]);
    stats->offline = atomic_load(&q->counters[OFFLINE]);
    stats->heartbeats = atomic_load(&q->counters[HEARTBEATS]);
    stats->heartbeats_skipped = atomic_load(&q->counters[SKIPPED]);
    stats->publish_failures = atomic_load(&q->counters[PUBLISH_FAILURES]);
    stats->subscribe_failures = atomic_load(&q->counters[SUBSCRIBE_FAILURES]);
    stats->signals = atomic_load(&q->counters[SIGNALS]);
    stats->signals_rejected = atomic_load(&q->counters[REJECTED]);
    stats->unbinds = atomic_load(&q->counters[UNBINDS]);
    stats->errors = atomic_load(&q->counters[ERRORS]);
    stats->events_dropped = atomic_load(&q->counters[DROPPED]);
    stats->connected = atomic_load(&q->online);
}
