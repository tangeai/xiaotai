// SPDX-License-Identifier: MIT
/* ESP-IDF MQTT port (xiaotai/port/mqtt.h) on the locked stock esp-mqtt client:
 * native events are copied into a bounded mailbox and delivered one at a time
 * on the port's owner task (esp-idf/mqtt_stock.inc). Taken from the 2.x SDK
 * with its stock backend only. */
#include "../common/mqtt_config.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port_config.h"
#include "sdkconfig.h"
#include "mqtt_client.h"
#include "../common/mqtt_stop.h"
#include "mqtt_result.h"
#include "mqtt_link_guard.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "mqtt_client_priv.h"
#if defined(CONFIG_MQTT_DISABLE_API_LOCKS) || defined(CONFIG_MQTT_CUSTOM_OUTBOX)
#error "MQTT requires native API locking and the default outbox"
#endif
#if defined(CONFIG_XIAOTAI_PORT_MQTT_NATIVE_OVERLAY) && CONFIG_XIAOTAI_PORT_MQTT_NATIVE_OVERLAY
#error "3.0 carries only the stock esp-mqtt backend; the source overlay stays in the 2.x SDK"
#endif
#if CONFIG_MQTT_TRANSPORT_SSL && CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#define NATIVE_TLS 1
#else
#define NATIVE_TLS 0
#endif
#include <limits.h>
#include <stddef.h>
#include <pthread.h>
#if !CONFIG_FREERTOS_TLSP_DELETION_CALLBACKS
#error "MQTT requires FreeRTOS TLS deletion callbacks"
#endif
#include <stdatomic.h>
#include <string.h>

#if CONFIG_MQTT_TASK_STACK_ON_EXTERNAL_MEMORY
#error "XiaoTai MQTT requires an internal client task stack"
#endif
#if !CONFIG_MQTT_PROTOCOL_311
#error "XiaoTai MQTT requires MQTT 3.1.1"
#endif


typedef struct mqtt_stock mqtt_stock_t;

struct xiaotai_mqtt {
    mqtt_stop_t stop;
    mqtt_port_config_t config;
    esp_mqtt_client_handle_t native;
    xiaotai_mutex_t management;
    unsigned borrowers;
    bool disabled;
    atomic_bool entered, frozen;
    xiaotai_mqtt_t *next_client;
    atomic_bool connected;
    atomic_uint connects, disconnects, errors, messages, fragments, published, publish_failures, outbox_full;
    char topic[XIAOTAI_MQTT_TOPIC_MAX];
    size_t topic_size, total, next;
    int32_t packet;
    uint8_t qos;
    bool retained, duplicate;
    mqtt_stock_t *stock;
};

_Static_assert(offsetof(xiaotai_mqtt_t, stop) == 0, "shared stop must be first");

#define ADD(c, key) atomic_fetch_add_explicit(&(c)->key, 1, memory_order_relaxed)

static void lock_client(xiaotai_mqtt_t *c) { xiaotai_mutex_lock(&c->management, XIAOTAI_WAIT_FOREVER); }
static void unlock_client(xiaotai_mqtt_t *c) { xiaotai_mutex_unlock(&c->management); }
static _Thread_local bool on_owner;

static bool owner_current(xiaotai_mqtt_t *c)
{
    (void)c;
    return on_owner;
}

static void emit(xiaotai_mqtt_t *c, const xiaotai_mqtt_event_t *event)
{
    lock_client(c);
    bool admitted = c->stop.phase == MQTT_STARTED;
    unlock_client(c);
    /* Only the serial owner emits. Joining it drains any admitted handler. */
    if (admitted) c->config.value.handler(c->config.value.ctx, event);
}

static void protocol_error(xiaotai_mqtt_t *c, int detail, int32_t message_id)
{
    ADD(c, errors);
    emit(c, &(xiaotai_mqtt_event_t){
        .kind = XIAOTAI_MQTT_ERROR, .error = XIAOTAI_MQTT_ERROR_PROTOCOL, .detail = detail,
        .message_id = message_id,
    });
}

static void report_error(xiaotai_mqtt_t *c, const esp_mqtt_error_codes_t *err)
{
    if (!err || err->error_type == MQTT_ERROR_TYPE_NONE || err->error_type == MQTT_ERROR_TYPE_SUBSCRIBE_FAILED) {
        protocol_error(c, err ? err->error_type : 0, 0);
        return;
    }
    xiaotai_mqtt_event_t event = {.kind = XIAOTAI_MQTT_ERROR};
    if (err->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
        event.error = XIAOTAI_MQTT_ERROR_REFUSED;
        event.detail = err->connect_return_code;
    } else if (err->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
        if (err->esp_tls_stack_err || err->esp_tls_cert_verify_flags) {
            event.error = XIAOTAI_MQTT_ERROR_TLS;
            event.detail = err->esp_tls_stack_err ? err->esp_tls_stack_err : err->esp_tls_cert_verify_flags;
        } else {
            event.error = XIAOTAI_MQTT_ERROR_TRANSPORT;
            event.detail = err->esp_transport_sock_errno ? err->esp_transport_sock_errno : err->esp_tls_last_esp_err;
        }
    } else {
        event.error = XIAOTAI_MQTT_ERROR_PROTOCOL;
        event.detail = err->error_type;
    }
    ADD(c, errors);
    emit(c, &event);
}

static void subscribed(xiaotai_mqtt_t *c, const esp_mqtt_event_t *native)
{
    if (!native->data || native->data_len < 1 || native->data_len > (int)XIAOTAI_MQTT_SUBSCRIBE_MAX) {
        protocol_error(c, MQTT_EVENT_SUBSCRIBED, native->msg_id > 0 ? native->msg_id : 0);
        return;
    }
    const uint8_t *codes = (const uint8_t *)native->data;
    for (int i = 0; i < native->data_len; ++i) {
        if (codes[i] > 2 && codes[i] != XIAOTAI_MQTT_REFUSED) {
            protocol_error(c, MQTT_EVENT_SUBSCRIBED, native->msg_id > 0 ? native->msg_id : 0);
            return;
        }
    }
    emit(c, &(xiaotai_mqtt_event_t){
        .kind = XIAOTAI_MQTT_SUBSCRIBED, .message_id = native->msg_id,
        .granted = codes, .granted_count = (size_t)native->data_len,
    });
}

static void data(xiaotai_mqtt_t *c, const esp_mqtt_event_t *native)
{
    const int offset = native->current_data_offset, size = native->data_len, total = native->total_data_len;
    if (offset < 0 || total < offset || size < 0 || size > total - offset || (size && !native->data) ||
        native->qos < 0 || native->qos > 2) goto invalid;
    /* An empty topic-only first event and its first payload can share offset
     * zero. Only a present topic starts a new cached message. */
    if (!c->topic_size) {
        if (offset || !native->topic || native->topic_len < 1 || native->topic_len > (int)sizeof(c->topic))
            goto invalid;
        c->topic_size = (size_t)native->topic_len;
        memcpy(c->topic, native->topic, c->topic_size);
        c->total = (size_t)total;
        c->next = 0;
        c->packet = native->msg_id;
        c->qos = (uint8_t)native->qos;
        c->retained = native->retain;
        c->duplicate = native->dup;
    } else if ((size_t)offset != c->next || (size_t)total != c->total || native->msg_id != c->packet ||
               (native->topic && ((size_t)native->topic_len != c->topic_size ||
                                  memcmp(native->topic, c->topic, c->topic_size)))) {
        goto invalid;
    }
    c->next = (size_t)(offset + size);
    ADD(c, fragments);
    if (c->next == c->total) ADD(c, messages);
    emit(c, &(xiaotai_mqtt_event_t){
        .kind = XIAOTAI_MQTT_DATA, .message_id = c->qos ? c->packet : 0,
        .topic = c->topic, .topic_size = c->topic_size, .data = (const uint8_t *)native->data,
        .size = (size_t)size, .offset = (size_t)offset, .total = (size_t)total,
        .qos = c->qos, .retained = c->retained, .duplicate = c->duplicate,
    });
    if (c->next == c->total) c->topic_size = 0;
    return;
invalid:
    c->topic_size = 0;
    protocol_error(c, MQTT_EVENT_DATA, 0);
}

static void native_event(void *arg, esp_event_base_t base, int32_t id, void *event_ptr)
{
    (void)base;
    xiaotai_mqtt_t *c = arg;
    const esp_mqtt_event_t *native = event_ptr;
    switch (id) {
    case MQTT_EVENT_CONNECTED:
        atomic_store_explicit(&c->connected, true, memory_order_release);
        ADD(c, connects);
        emit(c, &(xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_CONNECTED});
        break;
    case MQTT_EVENT_DISCONNECTED:
        c->topic_size = 0;
        atomic_store_explicit(&c->connected, false, memory_order_release);
        ADD(c, disconnects);
        emit(c, &(xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_DISCONNECTED});
        break;
    case MQTT_EVENT_SUBSCRIBED:
        if (native) subscribed(c, native);
        break;
    case MQTT_EVENT_PUBLISHED:
        if (native) emit(c, &(xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_PUBLISHED, .message_id = native->msg_id});
        break;
    case MQTT_EVENT_DATA:
        if (native) data(c, native);
        break;
    case MQTT_EVENT_ERROR:
        report_error(c, native ? native->error_handle : NULL);
        break;
    case MQTT_USER_EVENT:
        emit(c, &(xiaotai_mqtt_event_t){.kind = XIAOTAI_MQTT_WAKE});
        break;
    default: break;
    }
}

#include "mqtt_stock.inc"

xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **out)
{
    const xiaotai_mqtt_create_options_t options = {sizeof(options), XIAOTAI_MQTT_RECONNECT_AUTO};
    return xiaotai_mqtt_create_with_options(config, &options, out);
}

xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *config,
                                               const xiaotai_mqtt_create_options_t *options,
                                               xiaotai_mqtt_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (config && (config->task_stack_bytes > INT_MAX || config->outbox_limit_bytes > INT_MAX ||
                   (config->event_stack_bytes && (config->event_stack_bytes < 2560 ||
                                                  config->event_stack_bytes > 16384))))
        return XIAOTAI_ERR_INVALID_ARG;
    mqtt_port_config_t copied;
    bool disabled;
    xiaotai_err_t rc = mqtt_port_config_with_options(config, options, NATIVE_TLS, true, &copied, &disabled);
    if (rc != XIAOTAI_OK) return rc;
    xiaotai_mqtt_t *c = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*c));
    if (!c) { mqtt_port_config_clear(&copied); return XIAOTAI_ERR_NO_MEM; }
    c->config = copied;
    c->disabled = disabled;
    atomic_init(&c->entered, false);
    atomic_init(&c->frozen, false);
    atomic_init(&c->connected, false);
    atomic_init(&c->connects, 0); atomic_init(&c->disconnects, 0);
    atomic_init(&c->errors, 0); atomic_init(&c->messages, 0); atomic_init(&c->fragments, 0);
    atomic_init(&c->published, 0); atomic_init(&c->publish_failures, 0); atomic_init(&c->outbox_full, 0);
    rc = xiaotai_mutex_init(&c->management);
    if (rc != XIAOTAI_OK) {
        mqtt_port_config_clear(&c->config);
        xiaotai_mem_free(c);
        return rc;
    }
    rc = mqtt_stop_init(&c->stop, &ops);
    if (rc != XIAOTAI_OK) {
        xiaotai_mutex_deinit(&c->management);
        mqtt_port_config_clear(&c->config);
        xiaotai_mem_free(c);
        return rc;
    }
    const xiaotai_mqtt_config_t *cfg = &c->config.value;
    const esp_mqtt_client_config_t native = {
        .broker.address.uri = cfg->uri,
        .credentials = {.client_id = cfg->client_id, .username = cfg->username, .authentication.password = cfg->password},
        .session = {.protocol_ver = MQTT_PROTOCOL_V_3_1_1, .keepalive = cfg->keepalive_s},
        .network = {.reconnect_timeout_ms = (int)cfg->reconnect_ms,
                    .disable_auto_reconnect = disabled, .refresh_connection_after_ms = 0},
        .task.stack_size = (int)cfg->task_stack_bytes,
        .buffer = {.size = cfg->rx_buffer_bytes, .out_size = cfg->tx_buffer_bytes},
        .outbox.limit = cfg->outbox_limit_bytes,
#if NATIVE_TLS
        .broker.verification.crt_bundle_attach = c->config.tls ? esp_crt_bundle_attach : NULL,
#endif
    };
    c->native = esp_mqtt_client_init(&native);
    rc = c->native ? stock_attach(c) : XIAOTAI_ERR_NO_MEM;
    if (rc != XIAOTAI_OK) {
        if (c->native) esp_mqtt_client_destroy(c->native);
        mqtt_stop_deinit(&c->stop);
        xiaotai_mutex_deinit(&c->management);
        mqtt_port_config_clear(&c->config);
        xiaotai_mem_free(c);
        return rc;
    }
    track_client(c, true);
    *out = c;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    if (on_owner || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;
    lock_client(c);
    if (!mqtt_stop_quiescent(&c->stop)) {
        unlock_client(c);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    c->stop.phase = MQTT_STARTING;
    c->stop.ticket = 0;
    unlock_client(c);
    xiaotai_err_t rc = stock_start(c);
    lock_client(c);
    c->stop.phase = rc == XIAOTAI_OK ? MQTT_STARTED : MQTT_STOPPED;
    if (rc == XIAOTAI_OK) xiaotai_signal_give(&c->stock->ready);
    unlock_client(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_OK;
    if (on_owner || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;
    lock_client(c);
    if (!mqtt_stop_quiescent(&c->stop) || c->borrowers) {
        unlock_client(c);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    track_client(c, false);
    xiaotai_err_t rc = stock_destroy(c);
    if (rc != XIAOTAI_OK) {
        track_client(c, true);
        unlock_client(c);
        return XIAOTAI_FAIL;
    }
    unlock_client(c);
    mqtt_stop_deinit(&c->stop);
    xiaotai_mutex_deinit(&c->management);
    mqtt_port_config_clear(&c->config);
    xiaotai_mem_free(c);
    return XIAOTAI_OK;
}

static bool borrow(xiaotai_mqtt_t *c, uint64_t *epoch)
{
    lock_client(c);
    bool ok = c->stop.phase == MQTT_STARTED && atomic_load(&c->connected) && !atomic_load(&c->frozen);
    mqtt_stock_t *s = c->stock;
    xiaotai_mutex_lock(&s->mailbox, XIAOTAI_WAIT_FOREVER);
    ok = ok && s->link_up && c->native->state == MQTT_STATE_CONNECTED;
    *epoch = s->epoch;
    xiaotai_mutex_unlock(&s->mailbox);
    if (ok) ++c->borrowers;
    unlock_client(c);
    return ok;
}

static void release(xiaotai_mqtt_t *c)
{
    lock_client(c);
    --c->borrowers;
    unlock_client(c);
}

xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *c, const xiaotai_mqtt_topic_t *topics,
                                     size_t count, int32_t *message_id)
{
    if (message_id) *message_id = 0;
    if (!c || !message_id || !mqtt_port_topics_valid(topics, count)) return XIAOTAI_ERR_INVALID_ARG;
    uint64_t epoch;
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    if (borrow(c, &epoch)) {
        esp_mqtt_topic_t native[XIAOTAI_MQTT_SUBSCRIBE_MAX];
        for (size_t i = 0; i < count; ++i)
            native[i] = (esp_mqtt_topic_t){.filter = topics[i].topic, .qos = topics[i].qos};
        int id = 0;
        rc = stock_subscribe(c, epoch, native, (int)count, &id);
        if (rc == XIAOTAI_OK) *message_id = id;
        release(c);
    }
    return rc;
}

xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *c, const char *topic, const void *data_ptr,
                                   size_t size, uint8_t qos, xiaotai_mqtt_send_t send, int32_t *message_id)
{
    if (message_id) *message_id = 0;
    size_t bytes;
    if (!c || !mqtt_port_publish_size(topic, data_ptr, size, qos, send, &bytes)) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = XIAOTAI_ERR_INVALID_STATE;
    uint64_t epoch;
    bool admitted = borrow(c, &epoch);
    if (admitted) {
        const char *body = size ? data_ptr : NULL;
        int id = 0;
        rc = stock_publish(c, epoch, topic, body, (int)size, qos, send, bytes, &id);
        if (rc == XIAOTAI_OK) {
            if (message_id && qos) *message_id = id;
            ADD(c, published);
        }
    }
    if (rc != XIAOTAI_OK) ADD(c, publish_failures);
    if (rc == XIAOTAI_ERR_NO_MEM) ADD(c, outbox_full);
    if (admitted) release(c);
    return rc;
}

xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *c)
{
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    lock_client(c);
    bool active = c->stop.phase == MQTT_STARTED;
    if (active) stock_wake(c);
    unlock_client(c);
    return active ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

void xiaotai_mqtt_stats(xiaotai_mqtt_t *c, xiaotai_mqtt_stats_t *out)
{
    if (!out) return;
    *out = (xiaotai_mqtt_stats_t){0};
    if (!c) return;
#define READ(key) out->key = atomic_load_explicit(&c->key, memory_order_relaxed)
    READ(connects); READ(disconnects); READ(errors); READ(messages); READ(fragments);
    READ(published); READ(publish_failures); READ(outbox_full); READ(connected);
#undef READ
}
