// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
/* Single-step stock dispatch: enqueue a burst each time the owner would sleep. */
#include "mqtt_config.h"
#include "mqtt_stop.h"
#include "xiaotai/port_config.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef void *esp_event_base_t, *esp_mqtt_client_handle_t;
typedef struct {
    int error_type, connect_return_code, esp_tls_stack_err, esp_tls_cert_verify_flags;
    int esp_transport_sock_errno, esp_tls_last_esp_err;
} esp_mqtt_error_codes_t;
typedef struct {
    int event_id, msg_id, qos, retain, dup, data_len, topic_len, total_data_len, current_data_offset;
    char *topic, *data;
    esp_mqtt_error_codes_t *error_handle;
} esp_mqtt_event_t;
enum { MQTT_EVENT_CONNECTED, MQTT_EVENT_DISCONNECTED, MQTT_EVENT_SUBSCRIBED, MQTT_EVENT_PUBLISHED,
       MQTT_EVENT_DATA, MQTT_EVENT_ERROR, MQTT_USER_EVENT, MQTT_ERROR_TYPE_NONE,
       MQTT_ERROR_TYPE_SUBSCRIBE_FAILED, MQTT_ERROR_TYPE_CONNECTION_REFUSED, MQTT_ERROR_TYPE_TCP_TRANSPORT };

static unsigned bytes, live_payloads, step;
static bool fail;
static void *allocate(size_t n)
{
    if (fail) return NULL;
    bytes += n;
    ++live_payloads;
    return malloc(n);
}

static void release(void *p)
{
    if (p) {
        assert(live_payloads > 0);
        --live_payloads;
        free(p);
    }
}

static void drive(void);
static void native_deleted(void *arg) { (void)arg; }
#define xiaotai_mem_alloc(kind, n) allocate(n)
#define xiaotai_mem_calloc(kind, count, n) calloc(count, n)
#define xiaotai_mem_free release
#define xiaotai_mutex_init(...) XIAOTAI_OK
#define xiaotai_mutex_deinit(...)
#define xiaotai_mutex_lock(m, ...) ((void)(m))
#define xiaotai_mutex_unlock(m) ((void)(m))
#define xiaotai_signal_init(...) XIAOTAI_OK
#define xiaotai_signal_deinit(...)
#define xiaotai_signal_give(...)
#define xiaotai_signal_take(...) drive()
#define xiaotai_task_exit() return
#define esp_mqtt_client_register_event(...) XIAOTAI_OK
#include "receiver.inc"

static xiaotai_mqtt_t client;
static unsigned seen;

static void receive(void *ctx, const xiaotai_mqtt_event_t *event)
{
    (void)ctx;
    static const xiaotai_mqtt_event_kind_t expected[] = {
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_SUBSCRIBED,
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_ERROR, XIAOTAI_MQTT_DISCONNECTED, XIAOTAI_MQTT_CONNECTED,
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA,
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_ERROR,
        /* Case 4: gap + CONNECTED + SUBSCRIBED + DISCONNECTED (folded to final DISCONNECTED). */
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA,
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_ERROR, XIAOTAI_MQTT_DISCONNECTED,
        XIAOTAI_MQTT_SUBSCRIBED,
        /* Case 5: gap + CONNECTED + DISCONNECTED + CONNECTED (folded without stale replay). */
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA,
        XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_DATA, XIAOTAI_MQTT_ERROR, XIAOTAI_MQTT_DISCONNECTED,
        XIAOTAI_MQTT_CONNECTED,
    };
    assert(seen < sizeof expected / sizeof *expected && event->kind == expected[seen]);
    if (event->kind == XIAOTAI_MQTT_DATA) {
        assert(event->topic_size == 1 && *event->topic == 't');
        assert(event->offset == (seen == 1 ? 1024U : 0U));
        assert(event->size == (seen == 1 ? 3U : 1024U));
        for (size_t i = 0; i < event->size; ++i) assert(event->data[i] == 42);
    } else if (event->kind == XIAOTAI_MQTT_SUBSCRIBED) {
        assert(event->granted_count == 1 && *event->granted == 1);
    } else if (event->kind == XIAOTAI_MQTT_ERROR) {
        assert(event->detail == XIAOTAI_ERR_NO_MEM && client.topic_size == 0);
    }
    ++seen;
}

static void fragment(int offset, int total)
{
    char payload[1024];
    memset(payload, 42, sizeof payload);
    esp_mqtt_event_t packet = {.topic = offset ? NULL : "t", .topic_len = 1, .data = payload,
        .data_len = total - offset > 1024 ? 1024 : total - offset,
        .total_data_len = total, .current_data_offset = offset};
    stock_event(&client, NULL, MQTT_EVENT_DATA, &packet);
    memset(payload, 0, sizeof payload);
}

static void drive(void)
{
    assert(!live_payloads);
    switch (++step) {
    case 1:
        fragment(0, 1027);
        fragment(1024, 1027);
        stock_event(&client, NULL, MQTT_EVENT_SUBSCRIBED, &(esp_mqtt_event_t){.data = "\1", .data_len = 1});
        assert(bytes == 1027);
        break;
    case 2:
        fragment(0, 1027);
        fail = true;
        fragment(1024, 1027);
        stock_event(&client, NULL, MQTT_EVENT_DISCONNECTED, NULL);
        stock_event(&client, NULL, MQTT_EVENT_CONNECTED, NULL);
        fail = false;
        break;
    case 3:
        for (int i = 0; i < 7; ++i) fragment(0, 1024);
        assert(client.stock->count == 6);
        break;
    case 4:
        /* Gap active: CONNECTED followed by SUBSCRIBED and DISCONNECTED must fold
         * link state instead of queuing stale CONNECTED behind gap_after. */
        for (int i = 0; i < 7; ++i) fragment(0, 1024);
        stock_event(&client, NULL, MQTT_EVENT_CONNECTED, NULL);
        stock_event(&client, NULL, MQTT_EVENT_SUBSCRIBED, &(esp_mqtt_event_t){.data = "\1", .data_len = 1});
        stock_event(&client, NULL, MQTT_EVENT_DISCONNECTED, NULL);
        assert(client.stock->link_lost && !client.stock->link_up);
        break;
    case 5:
        assert(!atomic_load(&client.connected) && !client.stock->link_up);
        /* Symmetric gap folding: CONNECTED -> DISCONNECTED -> CONNECTED must not
         * replay stale CONNECTED or flip c->connected false with stale DISCONNECTED. */
        for (int i = 0; i < 7; ++i) fragment(0, 1024);
        stock_event(&client, NULL, MQTT_EVENT_CONNECTED, NULL);
        stock_event(&client, NULL, MQTT_EVENT_DISCONNECTED, NULL);
        stock_event(&client, NULL, MQTT_EVENT_CONNECTED, NULL);
        assert(client.stock->link_lost && client.stock->link_up);
        break;
    default:
        assert(atomic_load(&client.connected) && client.stock->link_up);
        fragment(0, 1024);
        fragment(0, 1024);
        client.stock->ending = true; /* Stop with pending copies: drain without delivery. */
    }
}

int main(void)
{
    (void)owner_current;
    client.config.value.rx_buffer_bytes = 1024;
    client.config.value.handler = receive;
    client.stop.phase = MQTT_STARTED;
    assert(stock_attach(&client) == XIAOTAI_OK);
    assert(!client.stock->payloads && bytes == 0);
    stock_owner(&client);
    assert(!client.stock->count && !live_payloads && seen == 32 && client.messages == 19);
    pthread_key_delete(client.stock->exit_key);
    free(client.stock);
    client.stock = NULL;
}
