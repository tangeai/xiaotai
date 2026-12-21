// SPDX-License-Identifier: MIT
/* Standalone test image. Only the local loopback socket is used. */
#include "../../../mqtt_result.h"
#include "xiaotai/port/os.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_transport.h"
#include "mqtt_client.h"
#include "mqtt_outbox.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include <stdatomic.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d\n", __LINE__); abort(); } } while (0)
#define OK(x) CHECK((x) == XIAOTAI_OK)
#define STATE(x) CHECK((x) == XIAOTAI_ERR_INVALID_STATE)
#define ARG(x) CHECK((x) == XIAOTAI_ERR_INVALID_ARG)
#define WAIT(x) do { int n = 1000; while (!(x) && --n) xiaotai_delay_ms(10); CHECK(n); } while (0)

static const xiaotai_mqtt_create_options_t disabled = {sizeof(disabled), XIAOTAI_MQTT_RECONNECT_DISABLED};
static xiaotai_mqtt_t *client;
static bool starting_peer;
static esp_mqtt_client_handle_t native;
static atomic_bool fail_transport, fail_stop, block_stop, stopping, block_write, writing, written;
static atomic_bool block_callback, in_callback, rearm, refuse, drop, acknowledge;
static atomic_uint wakes, acks, accepts, packets, connected, disconnected, waiters, last_ack;
static atomic_uint reduced_limits;
static atomic_uint stack_free = UINT_MAX, owner_free = UINT_MAX, broker_free = UINT_MAX;
static atomic_uint subscriptions, lost_posts;
static atomic_bool omit_suback, lose_link;

static void sample_min(atomic_uint *minimum)
{
    unsigned free_bytes = uxTaskGetStackHighWaterMark(NULL);
    unsigned old = atomic_load(minimum);
    while (free_bytes < old && !atomic_compare_exchange_weak(minimum, &old, free_bytes)) {}
}

ESP_EVENT_DECLARE_BASE(MQTT_EVENTS);
esp_err_t __real_esp_event_post_to(esp_event_loop_handle_t, esp_event_base_t, int32_t,
                                   const void *, size_t, TickType_t);
esp_err_t __wrap_esp_event_post_to(esp_event_loop_handle_t loop, esp_event_base_t base, int32_t id,
                                   const void *data, size_t size, TickType_t ticks)
{
    if (lose_link && base == MQTT_EVENTS &&
        (id == MQTT_EVENT_DISCONNECTED || id == MQTT_EVENT_CONNECTED)) {
        ++lost_posts;
        return ESP_ERR_NO_MEM;
    }
    return __real_esp_event_post_to(loop, base, id, data, size, ticks);
}

esp_transport_list_handle_t __real_esp_transport_list_init(void);
esp_transport_list_handle_t __wrap_esp_transport_list_init(void)
{
    return atomic_exchange(&fail_transport, false) ? NULL : __real_esp_transport_list_init();
}

esp_err_t __real_esp_mqtt_client_start(esp_mqtt_client_handle_t c);
esp_err_t __wrap_esp_mqtt_client_start(esp_mqtt_client_handle_t c)
{
    native = c;
    if (!starting_peer) STATE(xiaotai_mqtt_wake(client));
    return __real_esp_mqtt_client_start(c);
}

esp_err_t __real_esp_mqtt_client_stop(esp_mqtt_client_handle_t c);
esp_err_t __wrap_esp_mqtt_client_stop(esp_mqtt_client_handle_t c)
{
    stopping = true;
    WAIT(!block_stop);
    if (atomic_exchange(&fail_stop, false)) return ESP_FAIL;
    esp_err_t result = __real_esp_mqtt_client_stop(c);
    if (!strcmp(pcTaskGetName(NULL), "mqtt_cleanup")) sample_min(&stack_free);
    return result;
}

/* Reduce only the SDK limit. A two-byte body passes the port preflight
 * and exercises the actual native -2 branches without wrapping either API. */
esp_mqtt_client_handle_t __real_esp_mqtt_client_init(const esp_mqtt_client_config_t *);
esp_mqtt_client_handle_t __wrap_esp_mqtt_client_init(const esp_mqtt_client_config_t *config)
{
    esp_mqtt_client_config_t copy = *config;
    if (copy.outbox.limit == 10) {
        copy.outbox.limit = 1;
        ++reduced_limits;
    }
    return __real_esp_mqtt_client_init(&copy);
}

esp_mqtt_client_connection_state_t __real_esp_mqtt_client_get_state(esp_mqtt_client_handle_t);
esp_mqtt_client_connection_state_t __wrap_esp_mqtt_client_get_state(esp_mqtt_client_handle_t c)
{
    if (block_write) {
        writing = true;
        WAIT(!block_write);
    }
    return __real_esp_mqtt_client_get_state(c);
}

static atomic_uint grants, errors, queued, rejected, injected, at_wake;
static atomic_bool release_writers, interrupt_write, quit, finished, check_ticket;
static atomic_bool hold_exit, bit_visible, feeding;
static uint64_t callback_ticket;

/* Delay the native task after publishing STOPPED, before self-deletion. */
EventBits_t __real_xEventGroupSetBits(EventGroupHandle_t, EventBits_t);
EventBits_t __wrap_xEventGroupSetBits(EventGroupHandle_t group, EventBits_t bits)
{
    EventBits_t result = __real_xEventGroupSetBits(group, bits);
    if (hold_exit && bits == BIT0 && !strcmp(pcTaskGetName(NULL), "mqtt_task")) {
        bit_visible = true;
        WAIT(!hold_exit);
    }
    return result;
}
static _Thread_local int lock_count;
static esp_event_handler_t sink;
static void *sink_arg;

esp_err_t __real_esp_mqtt_client_register_event(esp_mqtt_client_handle_t, esp_mqtt_event_id_t,
                                             esp_event_handler_t, void *);
esp_err_t __wrap_esp_mqtt_client_register_event(esp_mqtt_client_handle_t c, esp_mqtt_event_id_t id,
                                             esp_event_handler_t handler, void *arg)
{
    sink = handler;
    sink_arg = arg;
    return __real_esp_mqtt_client_register_event(c, id, handler, arg);
}

bool __real_xiaotai_mutex_lock(xiaotai_mutex_t *, uint32_t);
bool __wrap_xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t timeout)
{
    /* Only the two designated writers pause after management + mailbox. */
    if (lock_count && !--lock_count) {
        ++queued;
        WAIT(release_writers);
    }
    return __real_xiaotai_mutex_lock(m, timeout);
}

int __real_esp_transport_write(esp_transport_handle_t, const char *, int, int);
int __wrap_esp_transport_write(esp_transport_handle_t t, const char *buf, int len, int ms)
{
    if (atomic_exchange(&interrupt_write, false)) {
        CHECK(len > 1 && __real_esp_transport_write(t, buf, 1, ms) == 1);
        CHECK(!shutdown(esp_transport_get_socket(t), SHUT_RDWR));
        return __real_esp_transport_write(t, buf + 1, len - 1, ms);
    }
    return __real_esp_transport_write(t, buf, len, ms);
}

static bool transfer(int fd, uint8_t *data, size_t count, bool writing_data)
{
    int64_t start = xiaotai_time_us();
    while (count && xiaotai_time_us() - start < 3000000) {
        int n = writing_data ? send(fd, data, count, 0) : recv(fd, data, count, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (n <= 0) return false;
        count -= n;
        data += n;
    }
    return !count;
}

static bool read_exact(int fd, uint8_t *data, size_t count) { return transfer(fd, data, count, false); }
static bool write_all(int fd, uint8_t *data, size_t count) { return transfer(fd, data, count, true); }

/* Probe packets are smaller than 128 bytes, so Remaining Length has one byte. */
static void broker(void *arg)
{
    int listener = *(int *)arg;
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        CHECK(fd >= 0);
        if (quit) { close(fd); break; }
        ++accepts;
        struct timeval poll = {.tv_usec = 50000};
        CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &poll, sizeof(poll)));
        CHECK(!setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &poll, sizeof(poll)));
        while (!atomic_exchange(&drop, false)) {
            uint8_t header[2], body[128];
            int n = recv(fd, header, 1, 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (n != 1 || !read_exact(fd, header + 1, 1)) break;
            CHECK(header[1] < sizeof(body));
            if (header[1] && !read_exact(fd, body, header[1])) break;
            if (header[0] == 0x10) {
                uint8_t reply[] = {0x20, 2, 0, refuse ? 5 : 0};
                if (!write_all(fd, reply, sizeof(reply)) || refuse) break;
            } else if ((header[0] >> 4) == 8) {
                ++subscriptions;
                if (omit_suback) continue;
                CHECK(header[1] >= 2);
                uint8_t ack[] = {0x90, 3, body[0], body[1], 1};
                CHECK(write_all(fd, ack, sizeof(ack)));
            } else if ((header[0] >> 4) == 3) {
                ++packets;
                if ((header[0] & 6) && acknowledge) {
                    CHECK(header[1] >= 5 && body[0] == 0 && body[1] == 1);
                    uint8_t ack[] = {0x40, 2, body[3], body[4]};
                    CHECK(write_all(fd, ack, sizeof(ack)));
                }
            } else if (header[0] == 0xe0) break;
        }
        close(fd);
    }
    close(listener);
    sample_min(&broker_free);
    finished = true;
    vTaskDelete(NULL);
}

static void event(void *ctx, const xiaotai_mqtt_event_t *e)
{
    sample_min(&owner_free);
    if (e->kind == XIAOTAI_MQTT_ERROR) ++errors;
    if (e->kind == XIAOTAI_MQTT_SUBSCRIBED) {
        CHECK(e->granted_count == 1 && e->granted[0] == 1);
        grants = e->message_id;
    }
    if (e->kind == XIAOTAI_MQTT_CONNECTED) ++connected;
    if (e->kind == XIAOTAI_MQTT_DISCONNECTED) ++disconnected;
    if (e->kind == XIAOTAI_MQTT_PUBLISHED) {
        if (feeding && e->message_id == 123 && ++injected == 2) {
            /* Refill the freed slot: WAKE must precede the ninth record. */
            esp_mqtt_event_t extra = {.msg_id = 123};
            sink(sink_arg, NULL, MQTT_EVENT_PUBLISHED, &extra);
        }
        last_ack = e->message_id;
        ++acks;
    }
    if (e->kind == XIAOTAI_MQTT_WAKE) {
        STATE(xiaotai_mqtt_start(client));
        STATE(xiaotai_mqtt_stop(client));
        STATE(xiaotai_mqtt_wait_stopped(client, 1, 0));
        if (atomic_exchange(&rearm, false)) OK(xiaotai_mqtt_wake(client));
        uint64_t invalid = 42;
        STATE(xiaotai_mqtt_request_stop(client, &invalid));
        CHECK(!invalid);
        STATE(xiaotai_mqtt_destroy(client));
        at_wake = injected;
        ++wakes;
        in_callback = true;
        WAIT(!block_callback);
        if (atomic_exchange(&check_ticket, false))
            STATE(xiaotai_mqtt_wait_stopped(client, callback_ticket, 0));
    }
}

static xiaotai_mqtt_config_t cfg = {
    .uri = "mqtt://127.0.0.1:18883", .client_id = "probe", .handler = event,
    .outbox_limit_bytes = 10, .reconnect_ms = 100,
};

static void create(void)
{
    OK(xiaotai_mqtt_create_with_options(&cfg, &disabled, &client));
    STATE(xiaotai_mqtt_wake(client));
}

static void start_online(void)
{
    unsigned before = connected;
    OK(xiaotai_mqtt_start(client));
    WAIT(connected == before + 1);
}

static void writer(void *arg)
{
    OK(xiaotai_mqtt_publish(client, "p", NULL, 0, 0, XIAOTAI_MQTT_SEND_NOW, NULL));
    written = true;
    vTaskDelete(NULL);
}

static void waiter(void *arg)
{
    OK(xiaotai_mqtt_wait_stopped(client, *(uint64_t *)arg, 10000));
    ++waiters;
    vTaskDelete(NULL);
}

static void lifecycle(void)
{
    uint64_t t, old;
    ARG(xiaotai_mqtt_wake(NULL));
    ARG(xiaotai_mqtt_wait_stopped(NULL, 1, 1));
    const uint32_t ms[] = {0, 1, INT32_MAX, INT32_MAX + 1U, UINT32_MAX};
    for (int i = 0; i < 5; ++i) {
        xiaotai_mqtt_config_t conf = cfg;
        conf.reconnect_ms = ms[i];
        for (int mode = 0; mode < 2; ++mode) {
            client = (void *)1;
            int rc = mode ? xiaotai_mqtt_create_with_options(&conf, &disabled, &client)
                          : xiaotai_mqtt_create(&conf, &client);
            if (i >= 3) CHECK(rc == XIAOTAI_ERR_INVALID_ARG && !client);
            else { OK(rc); OK(xiaotai_mqtt_destroy(client)); }
        }
    }
    xiaotai_mqtt_create_options_t bad = {sizeof(bad) - 1, 0};
    ARG(xiaotai_mqtt_create_with_options(&cfg, &bad, &client));
    CHECK(!client);
    bad = (xiaotai_mqtt_create_options_t){sizeof(bad), 99};
    ARG(xiaotai_mqtt_create_with_options(&cfg, &bad, &client));
    CHECK(!client);
    create();
    fail_transport = true;
    OK(xiaotai_mqtt_start(client));
    OK(xiaotai_mqtt_request_stop(client, &old));
    OK(xiaotai_mqtt_wait_stopped(client, old, 5000));
    CHECK(!fail_transport);
    unsigned down = disconnected;
    refuse = true;
    OK(xiaotai_mqtt_start(client));
    STATE(xiaotai_mqtt_wait_stopped(client, old, 0));
    WAIT(disconnected > down);
    refuse = false;
    rearm = true;
    OK(xiaotai_mqtt_wake(client));
    WAIT(wakes == 2);
    xiaotai_delay_ms(400);
    CHECK(accepts == 1 && !connected);
    OK(xiaotai_mqtt_stop(client));
    start_online();
    fail_stop = true;
    OK(xiaotai_mqtt_request_stop(client, &t));
    CHECK(t != old && xiaotai_mqtt_wait_stopped(client, t, 5000) == XIAOTAI_FAIL);
    STATE(xiaotai_mqtt_start(client));
    STATE(xiaotai_mqtt_wake(client));
    STATE(xiaotai_mqtt_destroy(client));
    OK(xiaotai_mqtt_stop(client));
    STATE(xiaotai_mqtt_wait_stopped(client, t, 0));
    start_online();
    stopping = writing = in_callback = false;
    block_callback = block_stop = block_write = true;
    OK(xiaotai_mqtt_wake(client));
    WAIT(in_callback);
    for (int i = 0; i < 32; ++i) OK(xiaotai_mqtt_wake(client));
    CHECK(xTaskCreate(writer, "write", 6144, NULL, 4, NULL) == pdPASS);
    WAIT(writing);
    OK(xiaotai_mqtt_request_stop(client, &t));
    STATE(xiaotai_mqtt_wake(client));
    STATE(xiaotai_mqtt_stop(client));
    CHECK(xiaotai_mqtt_wait_stopped(client, t, 1) == XIAOTAI_ERR_TIMEOUT && !stopping);
    xiaotai_mqtt_t *peer;
    OK(xiaotai_mqtt_create(&cfg, &peer));
    STATE(xiaotai_mqtt_wait_stopped(peer, t, 0));
    OK(xiaotai_mqtt_destroy(peer));
    block_write = false;
    WAIT(written && stopping);
    for (int i = 0; i < 2; ++i) CHECK(xTaskCreate(waiter, "wait", 3072, &t, 4, NULL) == pdPASS);
    CHECK(xiaotai_mqtt_wait_stopped(client, t, 0) == XIAOTAI_ERR_TIMEOUT);
    block_stop = false;
    WAIT(esp_mqtt_client_get_state(native) == MQTT_CLIENT_STATE_DISCONNECTED);
    CHECK(xiaotai_mqtt_wait_stopped(client, t, 1) == XIAOTAI_ERR_TIMEOUT);
    callback_ticket = t;
    check_ticket = true;
    block_callback = false;
    WAIT(waiters == 2);
    OK(xiaotai_mqtt_wait_stopped(client, t, 0));
    OK(xiaotai_mqtt_destroy(client));
    create();
    STATE(xiaotai_mqtt_wait_stopped(client, t, 0));
    start_online();
    CHECK(wakes == 3);
}

static void matrix(void)
{
    WAIT(packets == 1);
    unsigned before = packets;
    int32_t id;
    for (int mode = 0; mode <= 1; ++mode) for (int qos = 0; qos <= 1; ++qos) {
        id = -1;
        ARG(xiaotai_mqtt_publish(client, "#", NULL, 0, qos, mode, &id));
        CHECK(!id);
        if (mode || qos) {
            id = -1;
            CHECK(xiaotai_mqtt_publish(client, "oversize", NULL, 0, qos, mode, &id) == XIAOTAI_ERR_NO_MEM && !id);
        }
        /* Exercise the conservative decoder separately from the wire test. */
        for (int i = -1; i >= -3; --i) {
            int decoded = -1;
            CHECK(mqtt_publish_result(i, qos, false, &decoded) == XIAOTAI_FAIL && !decoded);
            if (i != -2) {
                decoded = -1;
                CHECK(mqtt_publish_result(i, qos, true, &decoded) == XIAOTAI_FAIL && !decoded);
            }
        }
        if (mode || qos) {
            CHECK(reduced_limits);
            xiaotai_mqtt_stats_t first, last;
            xiaotai_mqtt_stats(client, &first);
            id = -1;
            CHECK(xiaotai_mqtt_publish(client, "p", "xx", 2, qos, mode, &id) == XIAOTAI_ERR_NO_MEM && !id);
            xiaotai_mqtt_stats(client, &last);
            CHECK(last.outbox_full == first.outbox_full + 1 && last.published == first.published);
        }
        CHECK(!esp_mqtt_client_get_outbox_size(native) && packets == before && !acks);
    }
    xiaotai_delay_ms(1200);
    CHECK(packets == before && !acks && !esp_mqtt_client_get_outbox_size(native));
    unsigned prior_accepts = accepts, prior_disconnects = disconnected;
    OK(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
    CHECK(id > 0);
    WAIT(packets == before + 1);
    drop = true;
    WAIT(disconnected > prior_disconnects);
    int used = esp_mqtt_client_get_outbox_size(native);
    CHECK(used > 0);
    for (int i = 0; i < 3; ++i) {
        OK(xiaotai_mqtt_wake(client));
        xiaotai_delay_ms(150);
        CHECK(accepts == prior_accepts && packets == before + 1 && !acks);
        CHECK(esp_mqtt_client_get_outbox_size(native) == used);
    }
    /* Cross the stock 30 s expiry threshold while frozen. */
    xiaotai_delay_ms(31000);
    CHECK(accepts == prior_accepts && esp_mqtt_client_get_outbox_size(native) == used);
    for (int mode = 0; mode <= 1; ++mode) for (int qos = 0; qos <= 1; ++qos) {
        id = -1;
        STATE(xiaotai_mqtt_publish(client, "p", NULL, 0, qos, mode, &id));
        CHECK(!id);
    }
    OK(xiaotai_mqtt_stop(client));
    CHECK(!esp_mqtt_client_get_outbox_size(native));
    acknowledge = true;
    start_online();
    ++before;
    CHECK(packets == before && !acks);
    for (int mode = 0; mode <= 1; ++mode) for (int qos = 0; qos <= 1; ++qos) {
        unsigned count = acks;
        OK(xiaotai_mqtt_publish(client, "p", NULL, 0, qos, mode, &id));
        ++before;
        WAIT(packets == before);
        if (qos) {
            WAIT(acks == count + 1);
            CHECK(id > 0 && last_ack == id);
        } else CHECK(!id && acks == count);
        WAIT(!esp_mqtt_client_get_outbox_size(native));
    }
    /* Let the SDK accept an ACK while its copied record is behind a blocked
     * callback. A subsequent generation must never see that record. */
    in_callback = false;
    block_callback = true;
    OK(xiaotai_mqtt_wake(client));
    WAIT(in_callback);
    unsigned count = acks;
    OK(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
    WAIT(packets == before + 1 && !esp_mqtt_client_get_outbox_size(native));
    uint64_t t;
    OK(xiaotai_mqtt_request_stop(client, &t));
    block_callback = false;
    OK(xiaotai_mqtt_wait_stopped(client, t, 10000));
    start_online();
    CHECK(acks == count);
    OK(xiaotai_mqtt_stop(client));
    OK(xiaotai_mqtt_destroy(client));
}

/* A valid port topic too large for the SDK TX buffer makes make_publish
 * fail before obtaining a packet id. -1 must still be delivery unknown. */
static void native_error(void)
{
    xiaotai_mqtt_config_t small = cfg;
    small.outbox_limit_bytes = 0;
    small.tx_buffer_bytes = 128;
    char topic[257];
    memset(topic, 'p', sizeof(topic) - 1);
    topic[sizeof(topic) - 1] = 0;
    OK(xiaotai_mqtt_create_with_options(&small, &disabled, &client));
    start_online();
    for (int mode = 0; mode <= 1; ++mode) for (int qos = 0; qos <= 1; ++qos) {
        int32_t id = -1;
        CHECK(xiaotai_mqtt_publish(client, topic, NULL, 0, qos, mode, &id) == XIAOTAI_FAIL && !id);
    }
    OK(xiaotai_mqtt_stop(client));
    OK(xiaotai_mqtt_destroy(client));
}

static void stale_writer(void *arg)
{
    int32_t id = 42;
    xiaotai_mqtt_topic_t topic = {.topic = "p", .qos = 1};
    lock_count = 3;
    int rc = arg ? xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id)
                 : xiaotai_mqtt_subscribe(client, &topic, 1, &id);
    CHECK(rc == XIAOTAI_FAIL && !id && !lock_count);
    ++rejected;
    vTaskDelete(NULL);
}

static void race(bool reconnect, bool lose)
{
    queued = rejected = 0;
    release_writers = false;
    unsigned before = packets, up = connected, down = disconnected, subs = grants;
    CHECK(xTaskCreate(stale_writer, "pub", 6144, client, 4, NULL) == pdPASS);
    CHECK(xTaskCreate(stale_writer, "sub", 6144, NULL, 4, NULL) == pdPASS);
    WAIT(queued == 2);
    lost_posts = 0;
    lose_link = lose;
    refuse = !reconnect;
    drop = true;
    WAIT(disconnected > down);
    if (reconnect) WAIT(connected > up);
    lose_link = false;
    CHECK(lost_posts == (lose ? 2 : 0));
    release_writers = true;
    WAIT(rejected == 2);
    CHECK(packets == before && grants == subs && !esp_mqtt_client_get_outbox_size(native));
    refuse = false;
    WAIT(connected > up);
}

/* Keep a real QoS 1 packet beside the stale subscription. A partial
 * SUBSCRIBE write leaves the SDK item in the outbox despite returning -1. */
static void clean_session(bool fail_write)
{
    unsigned before = packets, up = connected, subs = subscriptions, count = acks;
    int32_t pub, id = 42;
    xiaotai_mqtt_topic_t topic = {.topic = "p", .qos = 1};
    acknowledge = false;
    omit_suback = true;
    grants = 0;
    OK(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &pub));
    WAIT(packets == before + 1);
    int used = esp_mqtt_client_get_outbox_size(native);
    CHECK(used > 0);
    if (fail_write) {
        interrupt_write = true;
        CHECK(xiaotai_mqtt_subscribe(client, &topic, 1, &id) == XIAOTAI_FAIL && !id && !interrupt_write);
    } else {
        OK(xiaotai_mqtt_subscribe(client, &topic, 1, &id));
        WAIT(subscriptions == subs + 1);
        CHECK(esp_mqtt_client_get_outbox_size(native) > used);
        ++subs;
        drop = true;
    }
    WAIT(connected > up);
    CHECK(esp_mqtt_client_get_outbox_size(native) == used);
    acknowledge = true;
    WAIT(acks == count + 1);
    CHECK(last_ack == pub && packets >= before + 2);
    WAIT(!esp_mqtt_client_get_outbox_size(native));
    xiaotai_delay_ms(2200);
    CHECK(subscriptions == subs && !grants);
    omit_suback = false;
    OK(xiaotai_mqtt_subscribe(client, &topic, 1, &id));
    WAIT(grants == id);
    CHECK(subscriptions == subs + 1 && !esp_mqtt_client_get_outbox_size(native));
}

static void auto_retry(void)
{
    xiaotai_mqtt_config_t conf = cfg;
    conf.outbox_limit_bytes = 0;
    unsigned prior = errors;
    fail_transport = true;
    OK(xiaotai_mqtt_create(&conf, &client));
    start_online();
    WAIT(errors > prior);
    int32_t id = 42;
    ARG(xiaotai_mqtt_subscribe(client, NULL, 0, &id));
    CHECK(!id);
    xiaotai_mqtt_topic_t topic = {.topic = "p", .qos = 1};
    OK(xiaotai_mqtt_subscribe(client, &topic, 1, &id));
    WAIT(grants == id);
    WAIT(!esp_mqtt_client_get_outbox_size(native));
    race(false, false);
    race(true, false);
    race(true, true);
    clean_session(false);
    clean_session(true);
    unsigned before = packets, count = acks;
    acknowledge = false;
    OK(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id));
    WAIT(packets == before + 1);
    int used = esp_mqtt_client_get_outbox_size(native);
    prior = errors;
    refuse = true;
    fail_transport = true;
    drop = true;
    WAIT(!fail_transport && errors > prior);
    xiaotai_delay_ms(31000);
    CHECK(used > 0 && esp_mqtt_client_get_outbox_size(native) == used && packets == before + 1);
    acknowledge = true;
    refuse = false;
    WAIT(acks == count + 1);
    CHECK(last_ack == id && packets == before + 2);
    interrupt_write = true;
    CHECK(xiaotai_mqtt_publish(client, "p", NULL, 0, 1, XIAOTAI_MQTT_SEND_NOW, &id) == XIAOTAI_FAIL && !id);
    CHECK(!interrupt_write);
    OK(xiaotai_mqtt_stop(client));
    OK(xiaotai_mqtt_destroy(client));
}

static void fairness(void)
{
    create();
    start_online();
    unsigned n = wakes;
    injected = 0;
    feeding = true;
    block_callback = true;
    in_callback = false;
    OK(xiaotai_mqtt_wake(client));
    WAIT(in_callback);
    for (int i = 0; i < 32; ++i) OK(xiaotai_mqtt_wake(client));
    esp_mqtt_event_t record = {.msg_id = 123};
    for (int i = 0; i < 8; ++i) sink(sink_arg, NULL, MQTT_EVENT_PUBLISHED, &record);
    block_callback = false;
    WAIT(wakes == n + 2);
    CHECK(at_wake == 8);
    WAIT(injected == 9);
    feeding = false;
    OK(xiaotai_mqtt_stop(client));
    CHECK(wakes == n + 2);
    OK(xiaotai_mqtt_destroy(client));
}

static void long_wait(void)
{
    xiaotai_mqtt_config_t conf = cfg;
    conf.reconnect_ms = INT32_MAX;
    xiaotai_mqtt_t *peer;
    unsigned down = disconnected, dials = accepts;
    refuse = true;
    OK(xiaotai_mqtt_create(&conf, &client));
    OK(xiaotai_mqtt_create(&conf, &peer));
    OK(xiaotai_mqtt_start(client));
    starting_peer = true;
    OK(xiaotai_mqtt_start(peer));
    starting_peer = false;
    WAIT(disconnected == down + 2);
    uint64_t a, b;
    OK(xiaotai_mqtt_request_stop(client, &a));
    OK(xiaotai_mqtt_request_stop(peer, &b));
    OK(xiaotai_mqtt_wait_stopped(peer, b, 5000));
    OK(xiaotai_mqtt_wait_stopped(client, a, 0));
    CHECK(accepts == dials + 2);
    OK(xiaotai_mqtt_destroy(peer));
    OK(xiaotai_mqtt_destroy(client));
    refuse = false;
}

static void pressure(void)
{
    create();
    start_online();
    hold_exit = true;
    uint64_t blocked;
    OK(xiaotai_mqtt_request_stop(client, &blocked));
    WAIT(bit_visible);
    CHECK(xiaotai_mqtt_wait_stopped(client, blocked, 50) == XIAOTAI_ERR_TIMEOUT);
    STATE(xiaotai_mqtt_destroy(client));
    hold_exit = false;
    OK(xiaotai_mqtt_wait_stopped(client, blocked, 5000));
    OK(xiaotai_mqtt_destroy(client));
    uintptr_t last = 0;
    unsigned reuse = 0;
    uint64_t ticket = 0;
    for (int i = 0; i < 100; ++i) {
        create();
        reuse += last == (uintptr_t)client;
        last = (uintptr_t)client;
        if (ticket) STATE(xiaotai_mqtt_wait_stopped(client, ticket, 0));
        fail_transport = true;
        OK(xiaotai_mqtt_start(client));
        OK(xiaotai_mqtt_request_stop(client, &ticket));
        OK(xiaotai_mqtt_wait_stopped(client, ticket, 5000));
        OK(xiaotai_mqtt_destroy(client));
    }
    printf("immediate destroy reuse=%u\n", reuse);

}

static void cycles(bool async)
{
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t baseline = 0, largest = 0;
    uint64_t old = 0;
    for (int i = 0; i <= 10; ++i) {
        create();
        start_online();
        if (async) {
            uint64_t t;
            OK(xiaotai_mqtt_request_stop(client, &t));
            CHECK(t && t != old);
            if (old) STATE(xiaotai_mqtt_wait_stopped(client, old, 0));
            OK(xiaotai_mqtt_wait_stopped(client, t, 10000));
            old = t;
        } else OK(xiaotai_mqtt_stop(client));
        OK(xiaotai_mqtt_destroy(client));
        /* Include idle-task reaping and TCP TIME_WAIT. */
        xiaotai_delay_ms(2 * CONFIG_LWIP_TCP_MSL + 2000);
        size_t free = heap_caps_get_free_size(caps);
        size_t block = heap_caps_get_largest_free_block(caps);
        printf("async=%d cycle=%d free=%zu largest=%zu min=%zu cleanup_stack_free=%u\n",
               async, i, free, block, heap_caps_get_minimum_free_size(caps), (unsigned)stack_free);
        if (i) CHECK(free == baseline && block >= largest);
        baseline = free;
        largest = block;
    }
}

void app_main(void)
{
    OK(esp_netif_init());
    OK(esp_event_loop_create_default());
    static int listener;
    listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(18883),
                                .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    CHECK(listener >= 0 && !bind(listener, (struct sockaddr *)&local, sizeof(local)) && !listen(listener, 2));
    CHECK(xTaskCreate(broker, "local_broker", 4096, &listener, 5, NULL) == pdPASS);
    lifecycle();
    matrix();
    native_error();
    /* Legacy AUTO must dial again after a refusal. */
    refuse = true;
    unsigned prior = disconnected;
    OK(xiaotai_mqtt_create(&cfg, &client));
    OK(xiaotai_mqtt_start(client));
    WAIT(disconnected > prior);
    prior = connected;
    refuse = false;
    WAIT(connected > prior);
    OK(xiaotai_mqtt_stop(client));
    OK(xiaotai_mqtt_destroy(client));
    fairness();
    auto_retry();
    long_wait();
    pressure();
    outbox_handle_t other = outbox_init();
    uint8_t byte = 1;
    outbox_message_t msg = {.data = &byte, .len = 1};
    CHECK(other && outbox_enqueue(other, &msg, 1));
    CHECK(outbox_delete_expired(other, 31002, 30000) == 1);
    outbox_destroy(other);
    cycles(false);
    cycles(true);
    quit = true;
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    CHECK(fd >= 0 && !connect(fd, (struct sockaddr *)&local, sizeof(local)));
    close(fd);
    WAIT(finished);
    printf("owner_free=%u broker_free=%u cleanup_free=%u\n",
           (unsigned)owner_free, (unsigned)broker_free, (unsigned)stack_free);
    puts("mqtt_target PASS");
}
