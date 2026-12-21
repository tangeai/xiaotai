// SPDX-License-Identifier: MIT
/* Standalone test image. Only the local loopback socket is used. */
#include "../../../mqtt_result.h"
#include "xiaotai/port/os.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_heap_caps.h"
#include "esp_transport.h"
#include "mqtt_client.h"
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdatomic.h>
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
static esp_mqtt_client_handle_t native;
static atomic_bool fail_transport, fail_stop, block_stop, stopping, block_write, writing, written;
static atomic_bool block_callback, in_callback, rearm, refuse, drop, acknowledge;
static atomic_uint wakes, acks, accepts, packets, connected, disconnected, waiters, last_ack;
static atomic_uint reduced_limits;
static atomic_uint stack_free;

esp_transport_list_handle_t __real_esp_transport_list_init(void);
esp_transport_list_handle_t __wrap_esp_transport_list_init(void)
{
    return atomic_exchange(&fail_transport, false) ? NULL : __real_esp_transport_list_init();
}

esp_err_t __real_esp_mqtt_client_start(esp_mqtt_client_handle_t c);
esp_err_t __wrap_esp_mqtt_client_start(esp_mqtt_client_handle_t c)
{
    native = c;
    STATE(xiaotai_mqtt_wake(client));
    return __real_esp_mqtt_client_start(c);
}

esp_err_t __real_esp_mqtt_client_stop(esp_mqtt_client_handle_t c);
esp_err_t __wrap_esp_mqtt_client_stop(esp_mqtt_client_handle_t c)
{
    stopping = true;
    WAIT(!block_stop);
    if (atomic_exchange(&fail_stop, false)) return ESP_FAIL;
    esp_err_t result = __real_esp_mqtt_client_stop(c);
    if (!strcmp(pcTaskGetName(NULL), "mqtt_cleanup")) stack_free = uxTaskGetStackHighWaterMark(NULL);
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

/* Probe packets are smaller than 128 bytes, so Remaining Length has one byte. */
static void broker(void *arg)
{
    int listener = *(int *)arg;
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        CHECK(fd >= 0);
        ++accepts;
        struct timeval poll = {.tv_usec = 50000};
        CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &poll, sizeof(poll)));
        while (!atomic_exchange(&drop, false)) {
            uint8_t header[2], body[128];
            int n = recv(fd, header, 1, 0);
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            if (n != 1 || recv(fd, header + 1, 1, 0) != 1) break;
            CHECK(header[1] < sizeof(body));
            if (header[1] && recv(fd, body, header[1], MSG_WAITALL) != header[1]) break;
            if (header[0] == 0x10) {
                uint8_t reply[] = {0x20, 2, 0, refuse ? 5 : 0};
                if (send(fd, reply, sizeof(reply), 0) != sizeof(reply) || refuse) break;
            } else if ((header[0] >> 4) == 3) {
                ++packets;
                if ((header[0] & 6) && acknowledge) {
                    CHECK(header[1] >= 5 && body[0] == 0 && body[1] == 1);
                    uint8_t ack[] = {0x40, 2, body[3], body[4]};
                    CHECK(send(fd, ack, sizeof(ack), 0) == sizeof(ack));
                }
            } else if (header[0] == 0xe0) break;
        }
        close(fd);
    }
}

static void event(void *ctx, const xiaotai_mqtt_event_t *e)
{
    if (e->kind == XIAOTAI_MQTT_CONNECTED) ++connected;
    if (e->kind == XIAOTAI_MQTT_DISCONNECTED) ++disconnected;
    if (e->kind == XIAOTAI_MQTT_PUBLISHED) {
        last_ack = e->message_id;
        ++acks;
    }
    if (e->kind == XIAOTAI_MQTT_WAKE) {
        STATE(xiaotai_mqtt_start(client));
        STATE(xiaotai_mqtt_stop(client));
        STATE(xiaotai_mqtt_wait_stopped(client, 1, 0));
        if (atomic_exchange(&rearm, false)) OK(xiaotai_mqtt_wake(client));
        ++wakes;
        in_callback = true;
        WAIT(!block_callback);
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
    refuse = true;
    OK(xiaotai_mqtt_start(client));
    STATE(xiaotai_mqtt_wait_stopped(client, old, 0));
    WAIT(disconnected);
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
    cycles(false);
    cycles(true);
    puts("mqtt_target PASS");
}
