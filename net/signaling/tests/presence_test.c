// SPDX-License-Identifier: MIT
/* Presence over the in-process MQTT broker (xiaotai_mqtt_host.h): online,
 * heartbeat, signal and offline events reach a module subscribed through the
 * framework's event queue (standing in for L2), across a broken connection, a
 * refused reconnect and a stop. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/presence.h"
#include "xiaotai_mqtt_host.h"

#define CHECK(condition)                                                                  \
    do {                                                                                  \
        if (!(condition)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                                      \
        }                                                                                 \
    } while (0)

#define STATUS "dev/test/status"
#define SIGNAL "dev/test/signal"
#define RECONNECT_MS 1000U

typedef struct {
    char name[24];
    int32_t value;
    char text[sizeof(((xiaotai_args_t *)0)->text)];
} record_t;

/* Written on the owner task, read by the test after drain(). */
static record_t s_records[32];
static size_t s_count;
static xiaotai_signal_t s_sync;

static void on_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (s_count >= sizeof(s_records) / sizeof(s_records[0])) return;
    record_t *r = &s_records[s_count++];
    snprintf(r->name, sizeof(r->name), "%s", event->name);
    r->value = event->args.value;
    snprintf(r->text, sizeof(r->text), "%s", event->args.text);
}

static xiaotai_err_t l2_init(void)
{
    static const char *const names[] = {XIAOTAI_EVENT_PRESENCE_CHANGED, XIAOTAI_EVENT_PRESENCE_HEARTBEAT,
                                        XIAOTAI_EVENT_PRESENCE_SIGNAL};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        const xiaotai_err_t result = xiaotai_event_subscribe(names[i], on_event, NULL);
        if (result != XIAOTAI_OK) return result;
    }
    return XIAOTAI_OK;
}

static void framework_restart(void) {}
static const xiaotai_module_t L2 = {.name = "l2", .init = l2_init};
static const xiaotai_module_t *const MODULES[] = {&L2};
static const xiaotai_framework_config_t FRAMEWORK = {
    .modules = MODULES,
    .module_count = 1,
    .restart = framework_restart,
};

static void give_sync(void *ctx) { (void)ctx; xiaotai_signal_give(&s_sync); }

/* The client task and then the owner have handled everything so far. */
static void drain(xiaotai_presence_t *p)
{
    if (p) CHECK(xiaotai_mqtt_host_flush(xiaotai_presence_client(p), 3000) == XIAOTAI_OK);
    CHECK(xiaotai_run(give_sync, NULL) == XIAOTAI_OK);
    CHECK(xiaotai_signal_take(&s_sync, 3000));
}

static void expect_event(size_t index, const char *name, int32_t value, const char *text)
{
    CHECK(index < s_count);
    CHECK(strcmp(s_records[index].name, name) == 0);
    CHECK(s_records[index].value == value);
    CHECK(strcmp(s_records[index].text, text) == 0);
}

static void expect_record(xiaotai_presence_t *p, const char *payload, uint8_t qos)
{
    xiaotai_mqtt_host_publication_t publication;
    char topic[64];
    char data[64];
    CHECK(xiaotai_mqtt_host_take(xiaotai_presence_client(p), &publication, topic, sizeof(topic), data,
                                 sizeof(data) - 1U) == XIAOTAI_OK);
    data[publication.size] = '\0';
    CHECK(strcmp(topic, STATUS) == 0);
    CHECK(strcmp(data, payload) == 0);
    CHECK(publication.qos == qos);
}

static void expect_no_record(xiaotai_presence_t *p)
{
    xiaotai_mqtt_host_publication_t publication;
    char topic[64];
    char data[64];
    CHECK(xiaotai_mqtt_host_take(xiaotai_presence_client(p), &publication, topic, sizeof(topic), data,
                                 sizeof(data)) != XIAOTAI_OK);
}

static void message(xiaotai_presence_t *p, const char *topic, const char *text, const size_t *fragments,
                    size_t count)
{
    CHECK(xiaotai_mqtt_host_message(xiaotai_presence_client(p), topic, text, strlen(text), 1, 7, false, false,
                                    fragments, count) == XIAOTAI_OK);
}

static void invalid_configs(void)
{
    xiaotai_presence_t *p = (xiaotai_presence_t *)&s_sync;
    xiaotai_presence_config_t config = {.uri = "mqtt://broker.invalid", .client_id = "t", .status_topic = STATUS};
    CHECK(xiaotai_presence_create(NULL, &p) == XIAOTAI_ERR_INVALID_ARG && p == NULL);
    CHECK(xiaotai_presence_create(&config, NULL) == XIAOTAI_ERR_INVALID_ARG);
    config.status_topic = NULL;
    CHECK(xiaotai_presence_create(&config, &p) == XIAOTAI_ERR_INVALID_ARG && p == NULL);
    config.status_topic = "";
    CHECK(xiaotai_presence_create(&config, &p) == XIAOTAI_ERR_INVALID_ARG);
    char longer[XIAOTAI_MQTT_TOPIC_MAX + 1U];
    memset(longer, 'a', sizeof(longer) - 1U);
    longer[sizeof(longer) - 1U] = '\0';
    config.status_topic = STATUS;
    config.signal_topic = longer;
    CHECK(xiaotai_presence_create(&config, &p) == XIAOTAI_ERR_INVALID_ARG && p == NULL);
    config.signal_topic = NULL;
    config.client_id = NULL;
    CHECK(xiaotai_presence_create(&config, &p) == XIAOTAI_ERR_INVALID_ARG && p == NULL);
    CHECK(xiaotai_presence_start(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_presence_heartbeat(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_presence_stop(NULL) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(xiaotai_presence_destroy(NULL) == XIAOTAI_OK);
    CHECK(xiaotai_presence_client(NULL) == NULL);
    xiaotai_presence_stats_t stats = {.online = 9};
    xiaotai_presence_stats(NULL, &stats);
    CHECK(stats.online == 0);
}

static void lifecycle(void)
{
    const xiaotai_presence_config_t config = {
        .uri = "mqtt://broker.invalid", .client_id = "presence-test", .reconnect_ms = RECONNECT_MS,
        .status_topic = STATUS, .signal_topic = SIGNAL,
    };
    xiaotai_presence_t *p = NULL;
    CHECK(xiaotai_presence_create(&config, &p) == XIAOTAI_OK && p != NULL);
    xiaotai_mqtt_t *client = xiaotai_presence_client(p);

    /* Not started: no heartbeat, nothing emitted. */
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_ERR_INVALID_STATE);

    /* Online: subscribe, an online record (QoS 1), one event. */
    CHECK(xiaotai_presence_start(p) == XIAOTAI_OK);
    drain(p);
    expect_event(0, XIAOTAI_EVENT_PRESENCE_CHANGED, 1, "");
    CHECK(s_count == 1);
    CHECK(xiaotai_mqtt_host_subscriptions(client) == 1);
    expect_record(p, "{\"type\":\"online\",\"seq\":1}", 1);

    /* Heartbeats while online: a record (QoS 0) and an event each. */
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_OK);
    drain(p);
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_OK);
    drain(p);
    expect_event(1, XIAOTAI_EVENT_PRESENCE_HEARTBEAT, 1, "");
    expect_event(2, XIAOTAI_EVENT_PRESENCE_HEARTBEAT, 2, "");
    expect_record(p, "{\"type\":\"heartbeat\",\"seq\":1}", 0);
    expect_record(p, "{\"type\":\"heartbeat\",\"seq\":2}", 0);

    /* Signals: a fragmented unbind, a plain envelope, a refused one, and one on
     * a topic presence does not own. Only the valid two reach L2. */
    static const char UNBIND[] = "{\"type\":\"unbind\",\"channel\":\"c1\"}";
    const size_t cuts[] = {0, 9, 3, sizeof(UNBIND) - 1U - 12U};
    message(p, SIGNAL, UNBIND, cuts, 4);
    message(p, SIGNAL, "{\"type\":\"call\"}", NULL, 0);
    message(p, SIGNAL, "{\"type\":5}", NULL, 0);
    message(p, "dev/other", "{\"type\":\"unbind\"}", NULL, 0);
    drain(p);
    CHECK(s_count == 5);
    expect_event(3, XIAOTAI_EVENT_PRESENCE_SIGNAL, (int32_t)(sizeof(UNBIND) - 1U), "unbind");
    expect_event(4, XIAOTAI_EVENT_PRESENCE_SIGNAL, (int32_t)strlen("{\"type\":\"call\"}"), "");

    /* The broker drops the connection: offline once, heartbeats skipped. */
    CHECK(xiaotai_mqtt_host_disconnect(client) == XIAOTAI_OK);
    drain(p);
    CHECK(s_count == 6);
    expect_event(5, XIAOTAI_EVENT_PRESENCE_CHANGED, 0, "");
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_OK);
    drain(p);
    CHECK(s_count == 6);
    expect_no_record(p);

    /* The first reconnect is refused: an error, still offline. */
    xiaotai_mqtt_host_connack(client, XIAOTAI_MQTT_ERROR_REFUSED, 5);
    xiaotai_mqtt_host_advance_ms(client, RECONNECT_MS);
    drain(p);
    CHECK(s_count == 6);
    xiaotai_presence_stats_t stats;
    xiaotai_presence_stats(p, &stats);
    CHECK(!stats.connected && stats.errors == 1);

    /* The next one is accepted: subscribed again, a fresh online record. */
    xiaotai_mqtt_host_connack(client, XIAOTAI_MQTT_ERROR_NONE, 0);
    xiaotai_mqtt_host_advance_ms(client, RECONNECT_MS);
    drain(p);
    CHECK(s_count == 7);
    expect_event(6, XIAOTAI_EVENT_PRESENCE_CHANGED, 1, "");
    CHECK(xiaotai_mqtt_host_subscriptions(client) == 1);
    expect_record(p, "{\"type\":\"online\",\"seq\":2}", 1);
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_OK);
    drain(p);
    expect_event(7, XIAOTAI_EVENT_PRESENCE_HEARTBEAT, 3, "");
    expect_record(p, "{\"type\":\"heartbeat\",\"seq\":3}", 0);

    /* A refused subscription is counted; presence stays online. */
    CHECK(xiaotai_mqtt_host_disconnect(client) == XIAOTAI_OK);
    drain(p);
    const uint8_t refused[] = {XIAOTAI_MQTT_REFUSED};
    CHECK(xiaotai_mqtt_host_suback(client, true, refused, 1) == XIAOTAI_OK);
    xiaotai_mqtt_host_advance_ms(client, RECONNECT_MS);
    drain(p);
    CHECK(s_count == 10);
    expect_event(8, XIAOTAI_EVENT_PRESENCE_CHANGED, 0, "");
    expect_event(9, XIAOTAI_EVENT_PRESENCE_CHANGED, 1, "");
    expect_record(p, "{\"type\":\"online\",\"seq\":3}", 1);

    /* Stop while online: offline once; destroy refuses nothing afterwards. */
    CHECK(xiaotai_presence_stop(p) == XIAOTAI_OK);
    drain(NULL);
    CHECK(s_count == 11);
    expect_event(10, XIAOTAI_EVENT_PRESENCE_CHANGED, 0, "");
    CHECK(xiaotai_presence_heartbeat(p) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(xiaotai_presence_stop(p) == XIAOTAI_OK);
    drain(NULL);
    CHECK(s_count == 11);

    xiaotai_presence_stats(p, &stats);
    CHECK(!stats.connected);
    CHECK(stats.online == 3 && stats.offline == 3);
    CHECK(stats.heartbeats == 3 && stats.heartbeats_skipped == 1);
    CHECK(stats.signals == 2 && stats.unbinds == 1 && stats.signals_rejected == 1);
    CHECK(stats.subscribe_failures == 1 && stats.publish_failures == 0);
    CHECK(stats.errors == 1 && stats.events_dropped == 0);
    CHECK(xiaotai_presence_destroy(p) == XIAOTAI_OK);
}

int main(void)
{
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    invalid_configs();
    CHECK(xiaotai_framework_start(&FRAMEWORK) == XIAOTAI_OK);
    lifecycle();
    xiaotai_framework_reset();
    puts("presence: online, heartbeat, signal, offline and reconnect reach L2 in order");
    return 0;
}
