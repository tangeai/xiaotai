// SPDX-License-Identifier: MIT
/* Device presence over the port's MQTT client: include/xiaotai/presence.h. */
#include "../internal/presence_frame.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include <stdio.h>
#include <string.h>
#include "xiaotai/framework.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/signal_scan.h"
#include "xiaotai/port/log.h"

enum {
    ONLINE, OFFLINE, HEARTBEATS, SKIPPED, PUBLISH_FAILURES, SUBSCRIBE_FAILURES,
    SIGNALS, REJECTED, UNBINDS, ERRORS, DROPPED, FRAMES, FRAMES_REJECTED, FRAMES_SENT, COUNTERS
};

struct xiaotai_presence {
    xiaotai_mqtt_t *client;
    presence_receiver_t receiver;
    void *receiver_ctx;
    char status_topic[XIAOTAI_MQTT_TOPIC_MAX];
    char signal_topic[XIAOTAI_MQTT_TOPIC_MAX];
    char frame_topic[XIAOTAI_MQTT_TOPIC_MAX];
    char reply_topic[XIAOTAI_MQTT_TOPIC_MAX];
    atomic_bool online, retry, heartbeat;
    atomic_uint_least32_t contacts_due_ms;
    atomic_uint revision, high, low;
    atomic_uint_least32_t counters[COUNTERS];
    /* Client task only. */
    uint64_t generation;
    presence_origin_t first;
    bool delivered;
    uint32_t contacts_delay_ms;
    uint32_t heartbeat_seq, online_seq;
    int32_t subscribe_id;
    xiaotai_signal_scan_t scan;
    int32_t subscribe_count, message_id;
    bool scanning, framing, frame_dropping, retained;
    size_t frame_size, total;
    char frame[PRESENCE_SIGNAL_MAX];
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

/* One writer on the MQTT task, or stop after it joins. Publish the two
 * halves together even on ports without 64-bit atomics. */
static void publish_connection(xiaotai_presence_t *p, uint64_t generation)
{
    atomic_fetch_add(&p->revision, 1U);
    atomic_store(&p->high, (uint32_t)(generation >> 32));
    atomic_store(&p->low, (uint32_t)generation);
    atomic_fetch_add(&p->revision, 1U);
    p->delivered = false;
    atomic_store(&p->retry, false);
    atomic_store(&p->contacts_due_ms, 0);
}

xiaotai_err_t presence_connection(xiaotai_presence_t *p, uint64_t *out)
{
    *out = 0;
    unsigned revision = atomic_load(&p->revision);
    uint64_t generation = (uint64_t)atomic_load(&p->high) << 32 | atomic_load(&p->low);
    if ((revision & 1U) || revision != atomic_load(&p->revision)) return XIAOTAI_ERR_BUSY;
    if (!generation) return XIAOTAI_ERR_INVALID_STATE;
    *out = generation;
    return XIAOTAI_OK;
}

static void set_online(xiaotai_presence_t *p, bool online)
{
    if (!online) publish_connection(p, 0);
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
    p->framing = false;
    p->frame_dropping = false;
    if (p->generation == UINT64_MAX) {
        set_online(p, false);
        count(p, ERRORS);
        return;
    }
    publish_connection(p, ++p->generation);
    p->subscribe_id = -1;
    xiaotai_mqtt_topic_t topics[2];
    size_t n = 0;
    if (p->signal_topic[0]) topics[n++] = (xiaotai_mqtt_topic_t){.topic = p->signal_topic, .qos = 1};
    if (p->frame_topic[0]) topics[n++] = (xiaotai_mqtt_topic_t){.topic = p->frame_topic, .qos = 1};
    p->subscribe_count = (int32_t)n;
    if (n && xiaotai_mqtt_subscribe(p->client, topics, n, &p->subscribe_id) != XIAOTAI_OK) {
        p->subscribe_id = -1;
        count(p, SUBSCRIBE_FAILURES);
    }
    (void)publish_record(p, "online", ++p->online_seq, 1);
    set_online(p, true);
}

static void on_subscribed(xiaotai_presence_t *p, const xiaotai_mqtt_event_t *event)
{
    if (event->message_id != p->subscribe_id) return;
    p->subscribe_id = -1;
    bool refused = event->granted_count != (size_t)p->subscribe_count;
    for (size_t i = 0; !refused && i < event->granted_count; ++i) refused = event->granted[i] >= XIAOTAI_MQTT_REFUSED;
    if (refused) count(p, SUBSCRIBE_FAILURES);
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

static bool topic_is(const char *topic, const xiaotai_mqtt_event_t *event)
{
    return topic[0] && event->topic && event->topic_size == strlen(topic) &&
           memcmp(event->topic, topic, event->topic_size) == 0;
}

static void deliver_unbind(xiaotai_presence_t *p)
{
    if (p->delivered || !atomic_load(&p->online)) return;
    p->delivered = !p->receiver(p->receiver_ctx, PRESENCE_UNBIND, p->first, NULL, 0);
    atomic_store(&p->retry, !p->delivered);
}

enum { CONTACTS_RETRY_MS = 100, CONTACTS_RETRY_MAX_MS = 1600 };

/* The MQTT task owns the backoff. Publish only a wrapping 32-bit deadline
 * for the scheduler, with zero reserved for a clean connection. */
static void schedule_contacts(xiaotai_presence_t *p, uint32_t delay_ms)
{
    p->contacts_delay_ms = delay_ms;
    uint32_t due = (uint32_t)(xiaotai_time_us() / 1000) + delay_ms;
    atomic_store(&p->contacts_due_ms, due ? due : 1U);
}

void presence_defer_contacts(xiaotai_presence_t *p)
{
    if (!atomic_load(&p->contacts_due_ms)) schedule_contacts(p, CONTACTS_RETRY_MS);
}

bool presence_coalesce_contacts(xiaotai_presence_t *p)
{
    if (atomic_load(&p->retry)) presence_defer_contacts(p);
    return atomic_load(&p->contacts_due_ms) != 0;
}

static bool contacts_due(xiaotai_presence_t *p)
{
    uint32_t due = atomic_load(&p->contacts_due_ms);
    return due && (uint32_t)((uint32_t)(xiaotai_time_us() / 1000) - due) <= INT32_MAX;
}

static void retry_contacts(xiaotai_presence_t *p)
{
    if (!contacts_due(p) || !atomic_load(&p->online)) return;
    if (!p->receiver(p->receiver_ctx, PRESENCE_CONTACTS_RETRY, p->first, NULL, 0)) {
        atomic_store(&p->contacts_due_ms, 0);
        return;
    }
    count(p, DROPPED);
    uint32_t delay = p->contacts_delay_ms * 2U;
    schedule_contacts(p, delay < CONTACTS_RETRY_MAX_MS ? delay : CONTACTS_RETRY_MAX_MS);
}

void presence_retry(xiaotai_presence_t *p)
{
    if (atomic_load(&p->retry) || contacts_due(p)) (void)xiaotai_mqtt_wake(p->client);
}

/* MQTT serializes messages. A new first fragment always replaces the
 * previous assembly, including when it belongs to another subscription. */
static void on_data(xiaotai_presence_t *p, const xiaotai_mqtt_event_t *event)
{
    if (!atomic_load(&p->online)) return;
    const bool cmd = topic_is(p->frame_topic, event);
    const bool notify = topic_is(p->signal_topic, event);
    if (!event->offset) {
        p->first.connection = p->generation;
        p->framing = cmd;
        p->scanning = notify;
        p->frame_dropping = false;
        p->frame_size = 0;
        p->total = event->total;
        p->message_id = event->message_id;
        p->retained = event->retained;
        if (notify || p->receiver) presence_scan_begin(&p->scan);
    }
    if (!p->framing && !p->scanning) {
        if (cmd && (!p->frame_dropping || p->message_id != event->message_id)) {
            p->message_id = event->message_id;
            p->frame_dropping = true;
            XIAOTAI_LOGW("presence", "topic=cmd total_len=%zu over=0 drop=1", event->total);
            count(p, FRAMES_REJECTED);
        }
        return;
    }
    const size_t limit = p->receiver ? PRESENCE_SIGNAL_MAX : XIAOTAI_PRESENCE_FRAME_MAX;
    const bool over = p->total > limit;
    if (p->first.connection != p->generation || cmd != p->framing || notify != p->scanning ||
        event->message_id != p->message_id ||
        event->retained != p->retained || event->total != p->total || event->offset != p->frame_size ||
        event->size > p->total - p->frame_size || (event->size && !event->data) ||
        (cmd && (!p->total || (over && !p->receiver)))) {
        XIAOTAI_LOGW("presence", "topic=%s total_len=%zu over=%d drop=1", p->framing ? "cmd" : "notify",
                     p->total, over);
        if (p->framing) {
            p->message_id = event->message_id;
            p->frame_dropping = true;
        }
        count(p, p->framing ? FRAMES_REJECTED : REJECTED);
        p->framing = p->scanning = false;
        return;
    }
    /* Unbind scanning is streaming and independent of the private size cap. */
    if (notify || p->receiver) xiaotai_signal_scan_feed(&p->scan, event->data, event->size);
    if (!over && (cmd || (p->receiver && !p->retained)) && event->size)
        memcpy(p->frame + p->frame_size, event->data, event->size);
    p->frame_size += event->size;
    if (p->frame_size != p->total) return;
    p->framing = p->scanning = false;
    if (!p->retained && (notify || p->receiver) && xiaotai_signal_scan_unbind(&p->scan)) {
        count(p, notify ? SIGNALS : FRAMES);
        count(p, UNBINDS);
        if (p->receiver && !atomic_load(&p->retry)) deliver_unbind(p);
        if (!over) memset(p->frame, 0, p->total);
        return;
    }
    if (over && p->receiver) {
        count(p, cmd ? FRAMES_REJECTED : REJECTED);
        return;
    }
    if (!over && p->receiver && !p->retained)
        XIAOTAI_LOGI("presence", "topic=%s total_len=%zu over=0 drop=0", cmd ? "cmd" : "notify", p->total);
    if (notify && !xiaotai_signal_scan_valid(&p->scan)) {
        count(p, REJECTED);
        return;
    }
    bool raw = cmd && p->total <= XIAOTAI_PRESENCE_FRAME_MAX;
    bool rejected = false;
    if (p->receiver && !over && (cmd || !p->retained)) {
        presence_source_t source = notify ? PRESENCE_NOTIFY : p->retained ? PRESENCE_RETAINED_CMD : PRESENCE_CMD;
        xiaotai_err_t e = p->receiver(p->receiver_ctx, source, p->first, p->frame, p->total);
        rejected = cmd && !raw && e == XIAOTAI_ERR_NOT_FOUND;
        raw = raw && e == XIAOTAI_ERR_NOT_FOUND;
        if (e && e != XIAOTAI_ERR_NOT_FOUND) count(p, DROPPED);
        if (!raw) memset(p->frame, 0, p->total);
    }
    if (cmd) {
        if (rejected) XIAOTAI_LOGW("presence", "topic=cmd total_len=%zu over=1 drop=1", p->total);
        count(p, rejected ? FRAMES_REJECTED : FRAMES);
    }
    if (raw) {
        const xiaotai_args_t args = {.value = (int32_t)p->total};
        if (xiaotai_event_emit(XIAOTAI_EVENT_PRESENCE_FRAME, &args, p->frame, p->total)) count(p, DROPPED);
    }
    if (!notify) return;
    count(p, SIGNALS);
}

static void on_mqtt(void *ctx, const xiaotai_mqtt_event_t *event)
{
    xiaotai_presence_t *p = ctx;
    switch (event->kind) {
    case XIAOTAI_MQTT_CONNECTED: on_connected(p); break;
    case XIAOTAI_MQTT_DISCONNECTED:
        p->scanning = false;
        p->framing = false;
        p->frame_dropping = false;
        set_online(p, false);
        break;
    case XIAOTAI_MQTT_SUBSCRIBED: on_subscribed(p, event); break;
    case XIAOTAI_MQTT_DATA: on_data(p, event); break;
    case XIAOTAI_MQTT_WAKE:
        if (atomic_load(&p->retry)) deliver_unbind(p);
        else retry_contacts(p);
        if (atomic_exchange(&p->heartbeat, false)) on_heartbeat(p);
        break;
    case XIAOTAI_MQTT_ERROR: count(p, ERRORS); break;
    default: break;
    }
}

xiaotai_err_t xiaotai_presence_create(const xiaotai_presence_config_t *config, xiaotai_presence_t **out)
{
    return presence_create_receiver(config, out, NULL, NULL, 0);
}

xiaotai_err_t presence_create_receiver(const xiaotai_presence_config_t *config, xiaotai_presence_t **out,
                                       presence_receiver_t receiver, void *ctx, uint64_t online)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!config || !config->uri || !config->client_id) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_presence_t *p = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*p));
    if (!p) return XIAOTAI_ERR_NO_MEM;
    if (!copy_topic(p->status_topic, config->status_topic, true) ||
        !copy_topic(p->signal_topic, config->signal_topic, false) ||
        !copy_topic(p->frame_topic, config->frame_topic, false) ||
        !copy_topic(p->reply_topic, config->reply_topic, false) ||
        (p->frame_topic[0] && !strcmp(p->frame_topic, p->signal_topic))) {
        xiaotai_mem_free(p);
        return XIAOTAI_ERR_INVALID_ARG;
    }
    p->first.online = online;
    p->receiver = receiver;
    p->receiver_ctx = ctx;
    atomic_init(&p->online, false);
    atomic_init(&p->revision, 0);
    atomic_init(&p->high, 0);
    atomic_init(&p->low, 0);
    atomic_init(&p->retry, false);
    atomic_init(&p->contacts_due_ms, 0);
    atomic_init(&p->heartbeat, false);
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
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    atomic_store(&p->heartbeat, true);
    xiaotai_err_t e = xiaotai_mqtt_wake(p->client);
    if (e) atomic_store(&p->heartbeat, false);
    return e;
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

static xiaotai_err_t publish_reply(xiaotai_presence_t *p, const void *data, size_t size, size_t limit)
{
    if (!p || !data || size == 0 || size > limit) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->reply_topic[0]) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!atomic_load(&p->online)) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_err_t sent =
        xiaotai_mqtt_publish(p->client, p->reply_topic, data, size, 1, XIAOTAI_MQTT_SEND_QUEUED, NULL);
    count(p, sent == XIAOTAI_OK ? FRAMES_SENT : PUBLISH_FAILURES);
    return sent;
}

xiaotai_err_t xiaotai_presence_publish(xiaotai_presence_t *p, const void *data, size_t size)
{
    return publish_reply(p, data, size, XIAOTAI_PRESENCE_FRAME_MAX);
}

xiaotai_err_t presence_publish_profile(xiaotai_presence_t *p, const void *data, size_t size)
{
    return publish_reply(p, data, size, PRESENCE_PROFILE_MAX);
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
    stats->frames = atomic_load(&q->counters[FRAMES]);
    stats->frames_rejected = atomic_load(&q->counters[FRAMES_REJECTED]);
    stats->frames_sent = atomic_load(&q->counters[FRAMES_SENT]);
    stats->connected = atomic_load(&q->online);
}
