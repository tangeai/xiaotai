// SPDX-License-Identifier: MIT
/* xiaotai/port/mqtt.h on Beken BK7258 (MQTT 3.1.1 over lwIP TCP + mbedTLS),
 * reusing port/common/mqtt_config.c and port/common/mqtt_stop.c.
 *
 * Guarantees:
 *   - io_lock serializes ALL socket/TLS reads, writes, and bk_mqtt_close_socket().
 *     Lock order is strictly io_lock -> lock. Handler callbacks run with
 *     neither lock held, gated by bk_mqtt_dispatch_event() so NO callback can
 *     ever fire after stop commits STOPPING / stop_requested.
 *   - Refcounted CA snapshot via bk_tls_ca_acquire()/release() prevents UAF
 *     when CA PEM is replaced concurrently.
 *   - Unacknowledged QoS 1 publishes stay retained in inflight list (counted
 *     against outbox_limit_bytes) until matching PUBACK arrives, and are
 *     re-queued with DUP=1 on reconnect (discarded on stop).
 *   - Unsupported QoS 2 is explicitly rejected outbound (XIAOTAI_ERR_NOT_SUPPORTED)
 *     and inbound (XIAOTAI_MQTT_ERROR_PROTOCOL + disconnect).
 *   - Only the owner task tracks keepalive deadlines and PINGRESP. */
#include "mqtt_internal.h"
#include "bk_internal.h"
#include "bk_sock_err.h"
#include <errno.h>
#include <string.h>

#define BK_MQTT_DEFAULT_STACK 6144U
#define BK_MQTT_DEFAULT_RX 2048U
#define BK_MQTT_DEFAULT_OUTBOX 8192U
#define BK_MQTT_MAX_EMPTY_READY_STREAK BK_SOCK_MAX_SPURIOUS_RETRIES

static bool bk_mqtt_is_owner(xiaotai_mqtt_t *c)
{
    return c->owner_running && xiaotai_task_is_current(&c->owner_task);
}

/* Gate EVERY user callback against stop_requested / STOPPING so no callback
 * can ever fire after stop admission closes. Caller holds neither lock. */
void bk_mqtt_dispatch_event(xiaotai_mqtt_t *c, const xiaotai_mqtt_event_t *ev)
{
    bk_mqtt_lock(c);
    if (c->stop_requested || c->stop.phase != MQTT_STARTED) {
        bk_mqtt_unlock(c);
        return;
    }
    c->in_callback = true;
    bk_mqtt_unlock(c);

    c->cfg.value.handler(c->cfg.value.ctx, ev);

    bk_mqtt_lock(c);
    c->in_callback = false;
    bk_mqtt_unlock(c);
}

/* Probe periodically even when application writes keep succeeding. The next
 * probe deadline is also the response deadline for the outstanding request. */
typedef struct {
    int64_t deadline_us;
    bool awaiting_response;
} mqtt_keepalive_t;

static bool mqtt_keepalive_tick(xiaotai_mqtt_t *c, mqtt_keepalive_t *ka, int64_t interval_us)
{
    if (xiaotai_time_us() < ka->deadline_us) return true;
    if (ka->awaiting_response) return false;

    static const uint8_t pingreq[] = {0xC0U, 0x00U};
    bk_mqtt_io_lock(c);
    const int rc = bk_mqtt_write_raw_locked(c, pingreq, sizeof(pingreq), BK_MQTT_IO_TIMEOUT_MS);
    bk_mqtt_io_unlock(c);
    if (rc != 0) return false;
    ka->deadline_us = xiaotai_time_us() + interval_us;
    ka->awaiting_response = true;
    return true;
}

static void mqtt_owner_task(void *arg)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)arg;
    const int64_t interval_us = (int64_t)c->cfg.value.keepalive_s * 1000000LL;
    mqtt_keepalive_t ka = {0};
    bool dialed_once = false;
    uint32_t empty_read_streak = 0U;

    for (;;) {
        bk_mqtt_lock(c);
        const bool stopping = c->stop_requested;
        const bool wake = c->wake_pending;
        c->wake_pending = false;
        const bool connected = c->stats.connected;
        bk_mqtt_unlock(c);

        if (stopping) break;

        if (wake) {
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_WAKE};
            bk_mqtt_dispatch_event(c, &ev);
        }

        if (!connected) {
            if (c->reconnect_disabled && dialed_once) {
                (void)xiaotai_task_wait_notify(50U);
                continue;
            }
            dialed_once = true;
            xiaotai_mqtt_error_t ekind = XIAOTAI_MQTT_ERROR_TRANSPORT;
            int32_t edetail = 0;
            if (bk_mqtt_dial_broker(c, &ekind, &edetail)) {
                ka = (mqtt_keepalive_t){.deadline_us = xiaotai_time_us() + interval_us};
                const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_CONNECTED};
                bk_mqtt_dispatch_event(c, &ev);
            } else {
                bk_mqtt_lock(c);
                ++c->stats.errors;
                bk_mqtt_unlock(c);
                const xiaotai_mqtt_event_t ev = {
                    .kind = XIAOTAI_MQTT_ERROR,
                    .error = ekind,
                    .detail = edetail,
                };
                bk_mqtt_dispatch_event(c, &ev);
                if (!c->reconnect_disabled) {
                    (void)xiaotai_task_wait_notify(c->cfg.value.reconnect_ms ? c->cfg.value.reconnect_ms : 3000U);
                }
            }
            continue;
        }

        if (!mqtt_keepalive_tick(c, &ka, interval_us) || !bk_mqtt_drain_outbox_once(c)) {
            empty_read_streak = 0U;
            bk_mqtt_close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            bk_mqtt_dispatch_event(c, &ev);
            continue;
        }

        /* Only read when TLS already holds buffered decrypted bytes or select()
         * reports the socket readable, eliminating 50 Hz empty lwip_recv() calls
         * while idle (which exposed bk_mqtt to BK7258 SMP global-errno races). */
        bk_mqtt_io_lock(c);
        const int fd = c->fd;
        const bool tls_pending =
            (fd >= 0 && c->tls_active &&
             (mbedtls_ssl_get_bytes_avail(&c->ssl) > 0U || mbedtls_ssl_check_pending(&c->ssl) != 0));
        const uint32_t rx_before = c->rx_progress;
        bk_mqtt_io_unlock(c);

        if (fd < 0) {
            empty_read_streak = 0U;
            bk_mqtt_close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            bk_mqtt_dispatch_event(c, &ev);
            continue;
        }

        int ready = 1;
        if (!tls_pending) {
            bk_mqtt_lock(c);
            const bool urgent = c->stop_requested || c->wake_pending || c->outbox_head != NULL;
            bk_mqtt_unlock(c);
            ready = bk_sock_wait_ready(fd, false, urgent ? 0U : BK_MQTT_POLL_SLICE_MS, NULL);
        }

        if (ready < 0) {
            empty_read_streak = 0U;
            bk_mqtt_close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            bk_mqtt_dispatch_event(c, &ev);
            continue;
        }
        if (ready == 0) {
            empty_read_streak = 0U;
            continue;
        }

        const int pkt_rc = bk_mqtt_handle_inbound_packet(c);
        if (pkt_rc == MQTT_RX_PINGRESP && xiaotai_time_us() < ka.deadline_us) {
            ka.awaiting_response = false;
        }
        if (pkt_rc < 0) {
            empty_read_streak = 0U;
            bk_mqtt_close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            bk_mqtt_dispatch_event(c, &ev);
            continue;
        }
        if (pkt_rc == 0) {
            bk_mqtt_io_lock(c);
            const bool progressed = (c->rx_progress != rx_before);
            bk_mqtt_io_unlock(c);
            if (progressed) {
                empty_read_streak = 0U;
            } else if (++empty_read_streak >= BK_MQTT_MAX_EMPTY_READY_STREAK) {
                empty_read_streak = 0U;
                bk_mqtt_close_socket(c);
                bk_mqtt_lock(c);
                ++c->stats.disconnects;
                bk_mqtt_unlock(c);
                const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
                bk_mqtt_dispatch_event(c, &ev);
                continue;
            } else {
                const uint32_t backoff = bk_sock_retry_backoff_ms(empty_read_streak);
                (void)xiaotai_task_wait_notify(backoff > 0U ? backoff : 1U);
            }
        } else {
            empty_read_streak = 0U;
        }
    }

    bk_mqtt_close_socket(c);
    bk_mqtt_lock(c);
    c->owner_running = false;
    bk_mqtt_unlock(c);
    xiaotai_task_exit();
}

/* Entered and returned locked (c->lock held) by port/common/mqtt_stop.c. */
static xiaotai_err_t bk_mqtt_cleanup(xiaotai_mqtt_t *c)
{
    c->stop_requested = true;
    c->wake_pending = false;
    if (c->owner_running) xiaotai_task_notify(&c->owner_task);
    while (c->owner_running || c->in_callback) {
        bk_mqtt_unlock(c);
        xiaotai_delay_ms(5U);
        bk_mqtt_lock(c);
    }
    /* Release c->lock around bk_mqtt_close_socket() to respect io_lock -> lock ordering. */
    bk_mqtt_unlock(c);
    bk_mqtt_close_socket(c);
    bk_mqtt_lock(c);
    bk_mqtt_clear_outbox_locked(c);
    c->stop_requested = false;
    return XIAOTAI_OK;
}

static const mqtt_stop_ops_t s_stop_ops = {
    .lock = bk_mqtt_lock,
    .unlock = bk_mqtt_unlock,
    .owner = bk_mqtt_is_owner,
    .cleanup = bk_mqtt_cleanup,
};

xiaotai_err_t xiaotai_mqtt_create_with_options(const xiaotai_mqtt_config_t *config,
                                               const xiaotai_mqtt_create_options_t *options,
                                               xiaotai_mqtt_t **client)
{
    if (client) *client = NULL;
    if (!client) return XIAOTAI_ERR_INVALID_ARG;

    mqtt_port_config_t copy = {0};
    bool disabled = false;
    const bool tls_supported = xiaotai_bk_tls_has_ca();
    xiaotai_err_t err =
        mqtt_port_config_with_options(config, options, tls_supported, true, &copy, &disabled);
    if (err != XIAOTAI_OK) return err;

    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, sizeof(*c));
    if (!c) {
        mqtt_port_config_clear(&copy);
        return XIAOTAI_ERR_NO_MEM;
    }
    const size_t rx_cap = copy.value.rx_buffer_bytes ? (size_t)copy.value.rx_buffer_bytes : BK_MQTT_DEFAULT_RX;
    c->rx_buf = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, rx_cap);
    if (!c->rx_buf) {
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return XIAOTAI_ERR_NO_MEM;
    }
    c->rx_cap = rx_cap;

    err = xiaotai_mutex_init(&c->lock);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(c->rx_buf);
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return err;
    }
    err = xiaotai_mutex_init(&c->io_lock);
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_deinit(&c->lock);
        xiaotai_mem_free(c->rx_buf);
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return err;
    }
    err = mqtt_stop_init(&c->stop, &s_stop_ops);
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_deinit(&c->io_lock);
        xiaotai_mutex_deinit(&c->lock);
        xiaotai_mem_free(c->rx_buf);
        mqtt_port_config_clear(&copy);
        xiaotai_mem_free(c);
        return err;
    }
    c->cfg = copy;
    c->reconnect_disabled = disabled;
    c->outbox_limit = copy.value.outbox_limit_bytes ? (size_t)copy.value.outbox_limit_bytes
                                                    : BK_MQTT_DEFAULT_OUTBOX;
    c->fd = -1;
    *client = c;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_create(const xiaotai_mqtt_config_t *config, xiaotai_mqtt_t **client)
{
    const xiaotai_mqtt_create_options_t opts = {
        .struct_size = sizeof(opts),
        .reconnect = XIAOTAI_MQTT_RECONNECT_AUTO,
    };
    return xiaotai_mqtt_create_with_options(config, &opts, client);
}

xiaotai_err_t xiaotai_mqtt_start(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr() || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;

    bk_mqtt_lock(client);
    if (!mqtt_stop_quiescent(&client->stop)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    client->stop.phase = MQTT_STARTING;
    client->stop.ticket = 0U;
    client->stop_requested = false;
    client->in_callback = false;
    client->wake_pending = false;
    client->owner_running = true;
    bk_mqtt_unlock(client);

    const uint32_t stack = client->cfg.value.task_stack_bytes ? client->cfg.value.task_stack_bytes
                                                              : BK_MQTT_DEFAULT_STACK;
    const xiaotai_task_config_t tcfg = {
        .name = "bk_mqtt",
        .entry = mqtt_owner_task,
        .arg = client,
        .stack_bytes = stack,
        .stack = XIAOTAI_MEM_BULK,
        .priority = 4U,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&tcfg, &client->owner_task);
    bk_mqtt_lock(client);
    if (err != XIAOTAI_OK) {
        client->owner_running = false;
        client->stop.phase = MQTT_STOPPED;
        bk_mqtt_unlock(client);
        return err;
    }
    client->stop.phase = MQTT_STARTED;
    bk_mqtt_unlock(client);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_destroy(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_OK;
    if (xiaotai_in_isr() || mqtt_stop_forbidden()) return XIAOTAI_ERR_INVALID_STATE;

    bk_mqtt_lock(client);
    if (!mqtt_stop_quiescent(&client->stop)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    bk_mqtt_clear_outbox_locked(client);
    bk_mqtt_unlock(client);

    mqtt_stop_deinit(&client->stop);
    xiaotai_mutex_deinit(&client->io_lock);
    xiaotai_mutex_deinit(&client->lock);
    xiaotai_mem_free(client->rx_buf);
    mqtt_port_config_clear(&client->cfg);
    xiaotai_mem_free(client);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_wake(xiaotai_mqtt_t *client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_in_isr()) return XIAOTAI_ERR_INVALID_STATE;
    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || client->stop_requested) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    client->wake_pending = true;
    xiaotai_task_notify(&client->owner_task);
    bk_mqtt_unlock(client);
    return XIAOTAI_OK;
}

void xiaotai_mqtt_stats(xiaotai_mqtt_t *client, xiaotai_mqtt_stats_t *stats)
{
    if (!client || !stats) return;
    bk_mqtt_lock(client);
    *stats = client->stats;
    bk_mqtt_unlock(client);
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void mqtt_bk_test_set_next_msg_id(xiaotai_mqtt_t *client, uint16_t next_id)
{
    if (!client) return;
    bk_mqtt_lock(client);
    client->next_msg_id = next_id;
    bk_mqtt_unlock(client);
}
#endif
