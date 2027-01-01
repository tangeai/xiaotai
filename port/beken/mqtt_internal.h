// SPDX-License-Identifier: MIT
#pragma once

/* Private client layout and lock order shared by the Beken MQTT units. */
#include "xiaotai/port/mqtt.h"
#include "mqtt_config.h"
#include "mqtt_stop.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#define BK_MQTT_IO_TIMEOUT_MS 5000U
#define BK_MQTT_POLL_SLICE_MS 20U

typedef struct mqtt_outbox_item {
    struct mqtt_outbox_item *next;
    uint16_t msg_id;
    uint8_t qos;
    size_t len;
    uint8_t data[];
} mqtt_outbox_item_t;

struct xiaotai_mqtt {
    mqtt_stop_t stop; /* MUST be first member for port/common/mqtt_stop.c */
    mqtt_port_config_t cfg;
    bool reconnect_disabled;
    xiaotai_mutex_t lock;
    xiaotai_mutex_t io_lock;
    xiaotai_task_t owner_task;
    bool owner_running;
    bool stop_requested;
    bool in_callback;
    bool wake_pending;
    int fd;
    bool tls_active;
    uint32_t bio_spurious_rx;
    uint32_t bio_spurious_tx;
    uint32_t rx_progress;
    int32_t last_sock_err;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config ssl_conf;
    mbedtls_x509_crt cacert;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    uint16_t next_msg_id;
    uint8_t *rx_buf;
    size_t rx_cap;
    mqtt_outbox_item_t *outbox_head;
    mqtt_outbox_item_t *outbox_tail;
    mqtt_outbox_item_t *inflight_head;
    mqtt_outbox_item_t *inflight_tail;
    size_t outbox_bytes;
    size_t outbox_limit;
    xiaotai_mqtt_stats_t stats;
};

static inline void bk_mqtt_lock(xiaotai_mqtt_t *c)
{
    (void)xiaotai_mutex_lock(&c->lock, XIAOTAI_WAIT_FOREVER);
}

static inline void bk_mqtt_unlock(xiaotai_mqtt_t *c)
{
    xiaotai_mutex_unlock(&c->lock);
}

static inline void bk_mqtt_io_lock(xiaotai_mqtt_t *c)
{
    (void)xiaotai_mutex_lock(&c->io_lock, XIAOTAI_WAIT_FOREVER);
}

static inline void bk_mqtt_io_unlock(xiaotai_mqtt_t *c)
{
    xiaotai_mutex_unlock(&c->io_lock);
}

enum { MQTT_RX_PINGRESP = 2 };

#define BK_MQTT_PRIVATE __attribute__((visibility("hidden")))

/* Close with neither lock held. Raw reads and writes require io_lock. */
BK_MQTT_PRIVATE void bk_mqtt_close_socket(xiaotai_mqtt_t *c);
BK_MQTT_PRIVATE bool bk_mqtt_dial_broker(xiaotai_mqtt_t *c, xiaotai_mqtt_error_t *err_kind, int32_t *err_detail);
BK_MQTT_PRIVATE int bk_mqtt_write_raw_locked(xiaotai_mqtt_t *c, const uint8_t *buf, size_t len, uint32_t timeout_ms);
BK_MQTT_PRIVATE int bk_mqtt_read_some_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms);
BK_MQTT_PRIVATE int bk_mqtt_read_exact_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms);

/* Dispatch with neither lock held. */
BK_MQTT_PRIVATE void bk_mqtt_dispatch_event(xiaotai_mqtt_t *c, const xiaotai_mqtt_event_t *ev);

/* Queue operations suffixed _locked require the client lock. */
BK_MQTT_PRIVATE void bk_mqtt_clear_outbox_locked(xiaotai_mqtt_t *c);
BK_MQTT_PRIVATE void bk_mqtt_requeue_inflight_locked(xiaotai_mqtt_t *c);
BK_MQTT_PRIVATE size_t bk_mqtt_encode_varint(uint8_t out[4], size_t len);
BK_MQTT_PRIVATE bool bk_mqtt_drain_outbox_once(xiaotai_mqtt_t *c);
BK_MQTT_PRIVATE int bk_mqtt_handle_inbound_packet(xiaotai_mqtt_t *c);
