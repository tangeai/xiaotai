// SPDX-License-Identifier: MIT
/* xiaotai/port/mqtt.h on Beken BK7258 (MQTT 3.1.1 over lwIP TCP + mbedTLS),
 * reusing port/common/mqtt_config.c and port/common/mqtt_stop.c.
 *
 * Guarantees:
 *   - io_lock serializes ALL socket/TLS reads, writes, and close_socket().
 *     Lock order is strictly io_lock -> lock. Handler callbacks run with
 *     neither lock held, gated by mqtt_dispatch_event() so NO callback can
 *     ever fire after stop commits STOPPING / stop_requested.
 *   - Refcounted CA snapshot via bk_tls_ca_acquire()/release() prevents UAF
 *     when CA PEM is replaced concurrently.
 *   - Unacknowledged QoS 1 publishes stay retained in inflight list (counted
 *     against outbox_limit_bytes) until matching PUBACK arrives, and are
 *     re-queued with DUP=1 on reconnect (discarded on stop).
 *   - Unsupported QoS 2 is explicitly rejected outbound (XIAOTAI_ERR_NOT_SUPPORTED)
 *     and inbound (XIAOTAI_MQTT_ERROR_PROTOCOL + disconnect).
 *   - Only the owner task tracks keepalive deadlines and PINGRESP. */
#include "xiaotai/port/mqtt.h"
#include "bk_internal.h"
#include "bk_sock_err.h"
#include "mqtt_config.h"
#include "mqtt_stop.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
_Static_assert(O_NONBLOCK == 1, "lwIP O_NONBLOCK must be 1; do not include <fcntl.h>");
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BK_MQTT_DEFAULT_STACK 6144U
#define BK_MQTT_DEFAULT_RX 2048U
#define BK_MQTT_DEFAULT_OUTBOX 8192U
#define BK_MQTT_IO_TIMEOUT_MS 5000U
#define BK_MQTT_POLL_SLICE_MS 20U
#define BK_MQTT_MAX_EMPTY_READY_STREAK BK_SOCK_MAX_SPURIOUS_RETRIES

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

static void bk_mqtt_lock(xiaotai_mqtt_t *c)
{
    (void)xiaotai_mutex_lock(&c->lock, XIAOTAI_WAIT_FOREVER);
}

static void bk_mqtt_unlock(xiaotai_mqtt_t *c)
{
    xiaotai_mutex_unlock(&c->lock);
}

static void bk_mqtt_io_lock(xiaotai_mqtt_t *c)
{
    (void)xiaotai_mutex_lock(&c->io_lock, XIAOTAI_WAIT_FOREVER);
}

static void bk_mqtt_io_unlock(xiaotai_mqtt_t *c)
{
    xiaotai_mutex_unlock(&c->io_lock);
}

static bool bk_mqtt_is_owner(xiaotai_mqtt_t *c)
{
    return c->owner_running && xiaotai_task_is_current(&c->owner_task);
}

static void free_item_list(mqtt_outbox_item_t **head, mqtt_outbox_item_t **tail)
{
    mqtt_outbox_item_t *it = *head;
    *head = NULL;
    *tail = NULL;
    while (it) {
        mqtt_outbox_item_t *next = it->next;
        xiaotai_mem_free(it);
        it = next;
    }
}

static void clear_outbox_locked(xiaotai_mqtt_t *c)
{
    free_item_list(&c->outbox_head, &c->outbox_tail);
    free_item_list(&c->inflight_head, &c->inflight_tail);
    c->outbox_bytes = 0U;
}

static void inflight_append_locked(xiaotai_mqtt_t *c, mqtt_outbox_item_t *it)
{
    it->next = NULL;
    if (c->inflight_tail) c->inflight_tail->next = it;
    else c->inflight_head = it;
    c->inflight_tail = it;
}

static void inflight_ack_locked(xiaotai_mqtt_t *c, uint16_t mid)
{
    mqtt_outbox_item_t *prev = NULL;
    mqtt_outbox_item_t *cur = c->inflight_head;
    while (cur) {
        if (cur->msg_id == mid) {
            if (prev) prev->next = cur->next;
            else c->inflight_head = cur->next;
            if (c->inflight_tail == cur) c->inflight_tail = prev;
            if (c->outbox_bytes >= cur->len) c->outbox_bytes -= cur->len;
            else c->outbox_bytes = 0U;
            xiaotai_mem_free(cur);
            return;
        }
        prev = cur;
        cur = cur->next;
    }
}

static bool inflight_remove_ptr_locked(xiaotai_mqtt_t *c, mqtt_outbox_item_t *target)
{
    mqtt_outbox_item_t *prev = NULL;
    mqtt_outbox_item_t *cur = c->inflight_head;
    while (cur) {
        if (cur == target) {
            if (prev) prev->next = cur->next;
            else c->inflight_head = cur->next;
            if (c->inflight_tail == cur) c->inflight_tail = prev;
            if (c->outbox_bytes >= cur->len) c->outbox_bytes -= cur->len;
            else c->outbox_bytes = 0U;
            xiaotai_mem_free(cur);
            return true;
        }
        prev = cur;
        cur = cur->next;
    }
    return false;
}

static bool packet_id_in_use_locked(const xiaotai_mqtt_t *c, uint16_t mid)
{
    for (const mqtt_outbox_item_t *it = c->inflight_head; it; it = it->next) {
        if (it->msg_id == mid) return true;
    }
    for (const mqtt_outbox_item_t *it = c->outbox_head; it; it = it->next) {
        if (it->msg_id == mid) return true;
    }
    return false;
}

static bool alloc_packet_id_locked(xiaotai_mqtt_t *c, uint16_t *out_mid)
{
    uint16_t cand = c->next_msg_id;
    for (uint32_t tries = 0U; tries < 65535U; ++tries) {
        ++cand;
        if (cand == 0U) cand = 1U;
        if (!packet_id_in_use_locked(c, cand)) {
            c->next_msg_id = cand;
            *out_mid = cand;
            return true;
        }
    }
    return false;
}

/* Re-queue all unacknowledged QoS 1 messages with MQTT DUP=1 at the front of
 * the outbox so a reconnected session retransmits them in order. */
static void requeue_inflight_locked(xiaotai_mqtt_t *c)
{
    if (!c->inflight_head) return;
    for (mqtt_outbox_item_t *it = c->inflight_head; it; it = it->next) {
        if (it->len > 0U) it->data[0] |= 0x08U; /* DUP flag */
    }
    c->inflight_tail->next = c->outbox_head;
    if (!c->outbox_head) c->outbox_tail = c->inflight_tail;
    c->outbox_head = c->inflight_head;
    c->inflight_head = NULL;
    c->inflight_tail = NULL;
}

/* Gate EVERY user callback against stop_requested / STOPPING so no callback
 * can ever fire after stop admission closes. Caller holds neither lock. */
static void mqtt_dispatch_event(xiaotai_mqtt_t *c, const xiaotai_mqtt_event_t *ev)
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

/* MUST be called with neither io_lock nor lock held. */
static void close_socket(xiaotai_mqtt_t *c)
{
    bk_mqtt_io_lock(c);
    bk_mqtt_lock(c);
    c->stats.connected = false;
    bk_mqtt_unlock(c);

    if (c->tls_active) {
        (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->ssl_conf);
        mbedtls_x509_crt_free(&c->cacert);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        c->tls_active = false;
    }
    if (c->fd >= 0) {
        lwip_close(c->fd);
        c->fd = -1;
    }
    c->bio_spurious_rx = 0U;
    c->bio_spurious_tx = 0U;
    c->last_sock_err = 0;
    bk_mqtt_io_unlock(c);
}

/* Wait until c->fd is ready for I/O, stop is requested, or deadline expires.
 * Caller MUST hold io_lock (and NOT hold c->lock); checks c->stop_requested
 * on every <=20 ms slice (and around bounded retry backoff) so
 * xiaotai_mqtt_stop() never stalls up to 5 s.
 * Returns: 1 = ready, 0 = timed out, -1 = socket error / invalid fd, -2 = stopped. */
static int mqtt_wait_io_until(xiaotai_mqtt_t *c, bool for_write, uint32_t spurious_cnt,
                              int64_t deadline)
{
    uint32_t backoff_ms = bk_sock_retry_backoff_ms(spurious_cnt);
    for (;;) {
        bk_mqtt_lock(c);
        const bool stopping = c->stop_requested;
        bk_mqtt_unlock(c);
        if (stopping) return -2;

        const int64_t left_us = deadline - xiaotai_time_us();
        if (left_us <= 0) return 0;
        const uint32_t wait_ms = left_us > (int64_t)BK_MQTT_POLL_SLICE_MS * 1000LL
                                     ? BK_MQTT_POLL_SLICE_MS
                                     : (uint32_t)((left_us + 999) / 1000);
        if (backoff_ms > 0U) {
            const uint32_t nap = backoff_ms < wait_ms ? backoff_ms : wait_ms;
            xiaotai_delay_ms(nap);
            backoff_ms = 0U;
            continue;
        }
        int wait_err = 0;
        const int r = bk_sock_wait_ready(c->fd, for_write, wait_ms, &wait_err);
        if (r != 0) {
            if (r < 0 && wait_err != 0) c->last_sock_err = wait_err;
            return r;
        }
    }
}

/* Caller MUST hold io_lock (and NOT hold c->lock). */
static int mqtt_write_raw_locked(xiaotai_mqtt_t *c, const uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (c->fd < 0) {
        c->last_sock_err = EBADF;
        return -1;
    }
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    size_t sent = 0U;
    uint32_t spurious_tx = 0U;
    c->bio_spurious_tx = 0U;
    c->last_sock_err = 0;
    while (sent < len) {
        if (xiaotai_time_us() >= deadline) {
            c->last_sock_err = ETIMEDOUT;
            return -1;
        }
        int n;
        if (c->tls_active) {
            n = mbedtls_ssl_write(&c->ssl, buf + sent, len - sent);
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) {
                const bool want_write = (n == MBEDTLS_ERR_SSL_WANT_WRITE);
                const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                const int wr = mqtt_wait_io_until(c, want_write, cnt, deadline);
                if (wr > 0) continue;
                c->last_sock_err =
                    (wr == 0) ? ETIMEDOUT
                              : (wr == -2) ? EINTR
                                           : bk_sock_read_error(c->fd, c->last_sock_err
                                                                           ? (int)c->last_sock_err
                                                                           : ECONNRESET);
                return -1;
            }
            if (n <= 0) {
                if (c->last_sock_err == 0) c->last_sock_err = n;
                return -1;
            }
        } else {
            n = (int)lwip_send(c->fd, buf + sent, len - sent, 0);
            const int err = errno;
            if (n < 0) {
                int resolved = err;
                if (bk_sock_send_is_would_block(c->fd, err, &spurious_tx, &resolved)) {
                    const int wr = mqtt_wait_io_until(c, true, spurious_tx, deadline);
                    if (wr > 0) continue;
                    c->last_sock_err =
                        (wr == 0) ? ETIMEDOUT
                                  : (wr == -2) ? EINTR
                                               : bk_sock_read_error(c->fd, c->last_sock_err
                                                                               ? (int)c->last_sock_err
                                                                               : ECONNRESET);
                    return -1;
                }
                c->last_sock_err = resolved;
                return -1;
            }
            if (n == 0) {
                c->last_sock_err = ECONNRESET;
                return -1;
            }
            spurious_tx = 0U;
        }
        sent += (size_t)n;
    }
    return 0;
}

/* Caller MUST hold io_lock. Returns >0 bytes read, 0 on EOF, -1 on error, -2 on timeout. */
static int mqtt_read_some_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    if (c->fd < 0) {
        c->last_sock_err = EBADF;
        return -1;
    }
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    uint32_t spurious_rx = 0U;
    c->bio_spurious_rx = 0U;
    c->last_sock_err = 0;
    for (;;) {
        int n;
        if (c->tls_active) {
            n = mbedtls_ssl_read(&c->ssl, buf, len);
            if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                if (timeout_ms == 0U) return -2;
                const bool want_write = (n == MBEDTLS_ERR_SSL_WANT_WRITE);
                const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                const int wr = mqtt_wait_io_until(c, want_write, cnt, deadline);
                if (wr > 0) continue;
                if (wr == 0) return -2;
                c->last_sock_err =
                    (wr == -2) ? EINTR
                               : bk_sock_read_error(c->fd, c->last_sock_err ? (int)c->last_sock_err
                                                                            : ECONNRESET);
                return -1;
            }
            if (n <= 0) {
                if (n < 0 && c->last_sock_err == 0) c->last_sock_err = n;
                return n;
            }
            ++c->rx_progress;
            return n;
        } else {
            n = (int)lwip_recv(c->fd, buf, len, 0);
            const int err = errno;
            if (n == 0) {
                /* Peer closed TCP connection (FIN EOF): never treat as EAGAIN. */
                return 0;
            }
            if (n < 0) {
                int resolved = err;
                if (bk_sock_recv_is_would_block(c->fd, err, &spurious_rx, &resolved)) {
                    if (timeout_ms == 0U) return -2;
                    const int wr = mqtt_wait_io_until(c, false, spurious_rx, deadline);
                    if (wr > 0) continue;
                    if (wr == 0) return -2;
                    c->last_sock_err =
                        (wr == -2) ? EINTR
                                   : bk_sock_read_error(c->fd, c->last_sock_err ? (int)c->last_sock_err
                                                                                : ECONNRESET);
                    return -1;
                }
                c->last_sock_err = resolved;
                return -1;
            }
            spurious_rx = 0U;
            ++c->rx_progress;
            return n;
        }
    }
}

/* Caller MUST hold io_lock. Reads exact `len` bytes or returns -1 on EOF/error/timeout. */
static int mqtt_read_exact_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    size_t got = 0U;
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    while (got < len) {
        const int64_t left_us = deadline - xiaotai_time_us();
        if (left_us <= 0) {
            c->last_sock_err = ETIMEDOUT;
            return -1;
        }
        const uint32_t rem_ms = (uint32_t)((left_us + 999) / 1000);
        const int n = mqtt_read_some_locked(c, buf + got, len - got, rem_ms);
        if (n <= 0) {
            if (n == -2) {
                c->last_sock_err = ETIMEDOUT;
            } else if (n == 0) {
                c->last_sock_err = ECONNRESET;
            } else if (c->last_sock_err == 0) {
                c->last_sock_err = ECONNRESET;
            }
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static size_t encode_varint(uint8_t out[4], size_t len)
{
    size_t n = 0U;
    do {
        uint8_t b = (uint8_t)(len % 128U);
        len /= 128U;
        if (len > 0U) b |= 0x80U;
        out[n++] = b;
    } while (len > 0U && n < 4U);
    return n;
}

static bool parse_uri_host_port(const char *uri, char *host, size_t host_cap, uint16_t *port, bool *tls)
{
    const char *p = NULL;
    if (strncmp(uri, "mqtts://", 8) == 0) {
        *tls = true;
        *port = 8883U;
        p = uri + 8;
    } else if (strncmp(uri, "mqtt://", 7) == 0) {
        *tls = false;
        *port = 1883U;
        p = uri + 7;
    } else {
        return false;
    }
    const char *end = p;
    while (*end && *end != ':' && *end != '/') ++end;
    const size_t hlen = (size_t)(end - p);
    if (hlen == 0U || hlen >= host_cap) return false;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    if (*end == ':') {
        const long parsed = strtol(end + 1, NULL, 10);
        if (parsed <= 0 || parsed > 65535) return false;
        *port = (uint16_t)parsed;
    }
    return true;
}

static int mqtt_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)ctx;
    const ssize_t n = lwip_send(c->fd, buf, len, 0);
    const int err = errno;
    if (n > 0) {
        c->bio_spurious_tx = 0U;
        return (int)n;
    }
    if (n == 0) return len == 0U ? 0 : -1;
    int resolved = err;
    if (bk_sock_send_is_would_block(c->fd, err, &c->bio_spurious_tx, &resolved)) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    c->last_sock_err = resolved;
    return -1;
}

static int mqtt_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    xiaotai_mqtt_t *c = (xiaotai_mqtt_t *)ctx;
    const ssize_t n = lwip_recv(c->fd, buf, len, 0);
    const int err = errno;
    if (n > 0) {
        c->bio_spurious_rx = 0U;
        ++c->rx_progress;
        return (int)n;
    }
    if (n == 0) {
        /* Peer closed TCP connection (FIN EOF): never treat as WANT_READ. */
        return 0;
    }
    int resolved = err;
    if (bk_sock_recv_is_would_block(c->fd, err, &c->bio_spurious_rx, &resolved)) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    c->last_sock_err = resolved;
    return -1;
}

static bool dial_broker(xiaotai_mqtt_t *c, xiaotai_mqtt_error_t *err_kind, int32_t *err_detail)
{
    *err_kind = XIAOTAI_MQTT_ERROR_TRANSPORT;
    *err_detail = 0;

    char host[128];
    uint16_t port = 0U;
    bool tls = false;
    if (!parse_uri_host_port(c->cfg.value.uri, host, sizeof(host), &port, &tls)) return false;

    const char *ca_pem = NULL;
    size_t ca_len = 0U;
    bk_tls_ca_t *ca_ref = tls ? bk_tls_ca_acquire(&ca_pem, &ca_len) : NULL;
    if (tls && (!ca_pem || ca_len == 0U)) {
        bk_tls_ca_release(ca_ref);
        *err_kind = XIAOTAI_MQTT_ERROR_TLS;
        return false;
    }

    char port_str[8];
    (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (lwip_getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
        bk_tls_ca_release(ca_ref);
        *err_detail = errno;
        return false;
    }

    bk_mqtt_io_lock(c);
    c->fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        *err_detail = errno;
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        return false;
    }
    const int flags = lwip_fcntl(c->fd, F_GETFL, 0);
    if (flags < 0 || lwip_fcntl(c->fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        *err_detail = errno;
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }

    int crc = lwip_connect(c->fd, res->ai_addr, res->ai_addrlen);
    const int conn_err = (crc != 0) ? errno : 0;
    if (crc != 0) {
        int check_err = conn_err;
        if (bk_sock_connect_in_progress(c->fd, conn_err, &check_err)) {
            const int64_t conn_deadline = xiaotai_time_us() + (int64_t)BK_MQTT_IO_TIMEOUT_MS * 1000LL;
            c->last_sock_err = 0;
            const int wr = mqtt_wait_io_until(c, true, 0U, conn_deadline);
            if (wr > 0) {
                int so_err = 0;
                if (bk_sock_connect_finished_ok(c->fd, &so_err)) {
                    crc = 0;
                } else {
                    *err_detail = so_err;
                }
            } else if (wr == 0) {
                *err_detail = ETIMEDOUT;
            } else if (wr == -2) {
                *err_detail = EINTR;
            } else {
                int so_err = (int)c->last_sock_err;
                if (so_err == 0) (void)bk_sock_connect_finished_ok(c->fd, &so_err);
                *err_detail = so_err ? so_err : ECONNREFUSED;
            }
        } else {
            *err_detail = check_err;
        }
    }
    lwip_freeaddrinfo(res);
    if (crc != 0) {
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }

    if (tls) {
        mbedtls_ssl_init(&c->ssl);
        mbedtls_ssl_config_init(&c->ssl_conf);
        mbedtls_x509_crt_init(&c->cacert);
        mbedtls_ctr_drbg_init(&c->drbg);
        mbedtls_entropy_init(&c->entropy);
        c->tls_active = true;

        int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                       (const unsigned char *)"xt_mqtt", 7U);
        if (rc == 0) {
            rc = mbedtls_x509_crt_parse(&c->cacert, (const unsigned char *)ca_pem, ca_len);
        }
        bk_tls_ca_release(ca_ref);
        ca_ref = NULL;

        if (rc == 0) {
            rc = mbedtls_ssl_config_defaults(&c->ssl_conf, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        }
        if (rc == 0) {
            mbedtls_ssl_conf_ca_chain(&c->ssl_conf, &c->cacert, NULL);
            mbedtls_ssl_conf_authmode(&c->ssl_conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_rng(&c->ssl_conf, mbedtls_ctr_drbg_random, &c->drbg);
            rc = mbedtls_ssl_setup(&c->ssl, &c->ssl_conf);
        }
        if (rc == 0) rc = mbedtls_ssl_set_hostname(&c->ssl, host);
        if (rc == 0) {
            mbedtls_ssl_set_bio(&c->ssl, c, mqtt_bio_send, mqtt_bio_recv, NULL);
            c->bio_spurious_rx = 0U;
            c->bio_spurious_tx = 0U;
            c->last_sock_err = 0;
            const int64_t hs_deadline = xiaotai_time_us() + (int64_t)BK_MQTT_IO_TIMEOUT_MS * 1000LL;
            do {
                rc = mbedtls_ssl_handshake(&c->ssl);
                if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    const bool want_write = (rc == MBEDTLS_ERR_SSL_WANT_WRITE);
                    const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                    const int wr = mqtt_wait_io_until(c, want_write, cnt, hs_deadline);
                    if (wr == 0) {
                        rc = MBEDTLS_ERR_SSL_TIMEOUT;
                        break;
                    }
                    if (wr < 0) {
                        c->last_sock_err =
                            (wr == -2) ? EINTR
                                       : bk_sock_read_error(c->fd, c->last_sock_err
                                                                       ? (int)c->last_sock_err
                                                                       : ECONNRESET);
                        rc = -1;
                        break;
                    }
                }
            } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        }
        if (rc != 0) {
            *err_kind = XIAOTAI_MQTT_ERROR_TLS;
            *err_detail = (rc == -1 && c->last_sock_err != 0) ? c->last_sock_err : rc;
            bk_mqtt_io_unlock(c);
            close_socket(c);
            return false;
        }
    } else {
        bk_tls_ca_release(ca_ref);
        ca_ref = NULL;
    }

    /* Send MQTT 3.1.1 CONNECT packet. */
    const char *cid = c->cfg.value.client_id;
    const size_t cid_len = strlen(cid);
    const char *user = c->cfg.value.username;
    const char *pass = c->cfg.value.password;
    const size_t ulen = user ? strlen(user) : 0U;
    const size_t plen = pass ? strlen(pass) : 0U;
    uint8_t cflags = 0x02U; /* CleanSession */
    if (user) cflags |= 0x80U;
    if (pass) cflags |= 0x40U;

    const size_t rem = 10U + 2U + cid_len + (user ? 2U + ulen : 0U) + (pass ? 2U + plen : 0U);
    uint8_t hdr[5];
    hdr[0] = 0x10U;
    const size_t hdr_len = 1U + encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, hdr_len + rem);
    if (!pkt) {
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }
    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hdr_len);
    pos += hdr_len;
    static const uint8_t proto[6] = {0x00, 0x04, 'M', 'Q', 'T', 'T'};
    memcpy(pkt + pos, proto, sizeof(proto));
    pos += sizeof(proto);
    pkt[pos++] = MQTT_PORT_VERSION;
    pkt[pos++] = cflags;
    const uint16_t ka = c->cfg.value.keepalive_s;
    pkt[pos++] = (uint8_t)(ka >> 8);
    pkt[pos++] = (uint8_t)(ka & 0xFFU);
    pkt[pos++] = (uint8_t)(cid_len >> 8);
    pkt[pos++] = (uint8_t)(cid_len & 0xFFU);
    memcpy(pkt + pos, cid, cid_len);
    pos += cid_len;
    if (user) {
        pkt[pos++] = (uint8_t)(ulen >> 8);
        pkt[pos++] = (uint8_t)(ulen & 0xFFU);
        memcpy(pkt + pos, user, ulen);
        pos += ulen;
    }
    if (pass) {
        pkt[pos++] = (uint8_t)(plen >> 8);
        pkt[pos++] = (uint8_t)(plen & 0xFFU);
        memcpy(pkt + pos, pass, plen);
        pos += plen;
    }

    const int wrc = mqtt_write_raw_locked(c, pkt, pos, BK_MQTT_IO_TIMEOUT_MS);
    xiaotai_mem_free(pkt);
    if (wrc != 0) {
        *err_detail = c->last_sock_err ? c->last_sock_err : ECONNRESET;
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }

    uint8_t connack[4] = {0};
    if (mqtt_read_exact_locked(c, connack, sizeof(connack), BK_MQTT_IO_TIMEOUT_MS) != 0) {
        *err_detail = c->last_sock_err ? c->last_sock_err : ECONNRESET;
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }
    if (connack[0] != 0x20U || connack[1] != 0x02U) {
        *err_kind = XIAOTAI_MQTT_ERROR_PROTOCOL;
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }
    if (connack[3] != 0x00U) {
        *err_kind = XIAOTAI_MQTT_ERROR_REFUSED;
        *err_detail = (int32_t)connack[3];
        bk_mqtt_io_unlock(c);
        close_socket(c);
        return false;
    }

    bk_mqtt_lock(c);
    c->stats.connected = true;
    ++c->stats.connects;
    requeue_inflight_locked(c);
    bk_mqtt_unlock(c);
    bk_mqtt_io_unlock(c);
    return true;
}

static bool drain_outbox_once(xiaotai_mqtt_t *c)
{
    for (;;) {
        bk_mqtt_lock(c);
        if (c->stop_requested || !c->stats.connected || !c->outbox_head) {
            bk_mqtt_unlock(c);
            return true;
        }
        mqtt_outbox_item_t *it = c->outbox_head;
        c->outbox_head = it->next;
        if (!c->outbox_head) c->outbox_tail = NULL;
        it->next = NULL;
        bk_mqtt_unlock(c);

        bk_mqtt_io_lock(c);
        const int rc = mqtt_write_raw_locked(c, it->data, it->len, BK_MQTT_IO_TIMEOUT_MS);
        bk_mqtt_io_unlock(c);

        bk_mqtt_lock(c);
        if (rc == 0) {
            ++c->stats.published;
            if (it->qos == 1U) {
                /* Retain unacknowledged QoS 1 item until matching PUBACK arrives. */
                inflight_append_locked(c, it);
                it = NULL;
            } else {
                if (c->outbox_bytes >= it->len) c->outbox_bytes -= it->len;
                else c->outbox_bytes = 0U;
            }
        } else {
            ++c->stats.publish_failures;
            if (it->qos == 1U && !c->stop_requested) {
                /* Keep QoS 1 item for retransmission on reconnect. */
                it->data[0] |= 0x08U;
                it->next = c->outbox_head;
                if (!c->outbox_head) c->outbox_tail = it;
                c->outbox_head = it;
                it = NULL;
            } else {
                if (c->outbox_bytes >= it->len) c->outbox_bytes -= it->len;
                else c->outbox_bytes = 0U;
            }
        }
        bk_mqtt_unlock(c);
        xiaotai_mem_free(it);
        if (rc != 0) return false;
    }
}

static void emit_protocol_error(xiaotai_mqtt_t *c, int32_t mid)
{
    bk_mqtt_lock(c);
    ++c->stats.errors;
    bk_mqtt_unlock(c);
    const xiaotai_mqtt_event_t ev = {
        .kind = XIAOTAI_MQTT_ERROR,
        .message_id = mid,
        .error = XIAOTAI_MQTT_ERROR_PROTOCOL,
    };
    mqtt_dispatch_event(c, &ev);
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
    const int rc = mqtt_write_raw_locked(c, pingreq, sizeof(pingreq), BK_MQTT_IO_TIMEOUT_MS);
    bk_mqtt_io_unlock(c);
    if (rc != 0) return false;
    ka->deadline_us = xiaotai_time_us() + interval_us;
    ka->awaiting_response = true;
    return true;
}

enum { MQTT_RX_PINGRESP = 2 };

/* Reads and dispatches one inbound MQTT 3.1.1 packet.
 * Returns: MQTT_RX_PINGRESP = valid response, 1 = other packet, 0 = no packet ready yet, -1 = transport/protocol disconnect. */
static int handle_inbound_packet(xiaotai_mqtt_t *c)
{
    bk_mqtt_io_lock(c);
    if (c->fd < 0) {
        bk_mqtt_io_unlock(c);
        return -1;
    }

    uint8_t b0 = 0U;
    const int r0 = mqtt_read_some_locked(c, &b0, 1U, 0U);
    if (r0 == -2) {
        bk_mqtt_io_unlock(c);
        return 0;
    }
    if (r0 <= 0) {
        bk_mqtt_io_unlock(c);
        return -1;
    }

    /* Decode MQTT Remaining Length (1..4 bytes). */
    size_t rem_len = 0U;
    size_t mult = 1U;
    bool varint_ok = false;
    for (int i = 0; i < 4; ++i) {
        uint8_t enc = 0U;
        if (mqtt_read_exact_locked(c, &enc, 1U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        rem_len += (size_t)(enc & 0x7FU) * mult;
        if ((enc & 0x80U) == 0U) {
            varint_ok = true;
            break;
        }
        mult *= 128U;
    }
    if (!varint_ok) {
        bk_mqtt_io_unlock(c);
        emit_protocol_error(c, 0);
        return -1;
    }

    const uint8_t pkt_type = (uint8_t)(b0 >> 4);
    const uint8_t pkt_flags = (uint8_t)(b0 & 0x0FU);

    if (pkt_type == 3U) { /* PUBLISH */
        const bool dup = ((pkt_flags >> 3) & 1U) != 0U;
        const uint8_t qos = (uint8_t)((pkt_flags >> 1) & 3U);
        const bool retained = (pkt_flags & 1U) != 0U;
        /* QoS 2 is unsupported (no PUBREC/PUBREL/PUBCOMP): reject explicitly. */
        if (qos >= 2U || rem_len < 2U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }

        uint8_t tlen_be[2];
        if (mqtt_read_exact_locked(c, tlen_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        const size_t tlen = ((size_t)tlen_be[0] << 8) | tlen_be[1];
        const size_t var_hdr = 2U + tlen + (qos > 0U ? 2U : 0U);
        if (tlen == 0U || tlen > XIAOTAI_MQTT_TOPIC_MAX || var_hdr > rem_len) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }

        char topic[XIAOTAI_MQTT_TOPIC_MAX + 1U];
        if (mqtt_read_exact_locked(c, (uint8_t *)topic, tlen, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        topic[tlen] = '\0';

        int32_t mid = 0;
        if (qos > 0U) {
            uint8_t mid_be[2];
            if (mqtt_read_exact_locked(c, mid_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
                bk_mqtt_io_unlock(c);
                return -1;
            }
            mid = (int32_t)(((uint16_t)mid_be[0] << 8) | mid_be[1]);
            if (mid == 0) {
                bk_mqtt_io_unlock(c);
                emit_protocol_error(c, 0);
                return -1;
            }
        }

        const size_t total = rem_len - var_hdr;
        if (total == 0U) {
            bk_mqtt_io_unlock(c);
            bk_mqtt_lock(c);
            ++c->stats.fragments;
            ++c->stats.messages;
            bk_mqtt_unlock(c);

            const xiaotai_mqtt_event_t ev = {
                .kind = XIAOTAI_MQTT_DATA,
                .message_id = mid,
                .topic = topic,
                .topic_size = tlen,
                .data = NULL,
                .size = 0U,
                .offset = 0U,
                .total = 0U,
                .qos = qos,
                .retained = retained,
                .duplicate = dup,
            };
            mqtt_dispatch_event(c, &ev);
        } else {
            size_t offset = 0U;
            while (offset < total) {
                const size_t left = total - offset;
                const size_t chunk = left < c->rx_cap ? left : c->rx_cap;
                if (mqtt_read_exact_locked(c, c->rx_buf, chunk, BK_MQTT_IO_TIMEOUT_MS) != 0) {
                    bk_mqtt_io_unlock(c);
                    return -1;
                }
                bk_mqtt_io_unlock(c);

                bk_mqtt_lock(c);
                ++c->stats.fragments;
                if (offset + chunk == total) ++c->stats.messages;
                bk_mqtt_unlock(c);

                const xiaotai_mqtt_event_t ev = {
                    .kind = XIAOTAI_MQTT_DATA,
                    .message_id = mid,
                    .topic = topic,
                    .topic_size = tlen,
                    .data = c->rx_buf,
                    .size = chunk,
                    .offset = offset,
                    .total = total,
                    .qos = qos,
                    .retained = retained,
                    .duplicate = dup,
                };
                mqtt_dispatch_event(c, &ev);
                offset += chunk;

                if (offset < total) {
                    bk_mqtt_lock(c);
                    const bool stopping = c->stop_requested;
                    bk_mqtt_unlock(c);
                    if (stopping) return -1;
                    bk_mqtt_io_lock(c);
                    if (c->fd < 0) {
                        bk_mqtt_io_unlock(c);
                        return -1;
                    }
                }
            }
        }

        if (qos == 1U) {
            const uint8_t puback[4] = {0x40U, 0x02U, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFF)};
            bk_mqtt_io_lock(c);
            const int ack_rc = mqtt_write_raw_locked(c, puback, sizeof(puback), BK_MQTT_IO_TIMEOUT_MS);
            bk_mqtt_io_unlock(c);
            if (ack_rc != 0) return -1;
        }
        return 1;
    }

    if (pkt_type == 4U) { /* PUBACK */
        if (pkt_flags != 0U || rem_len != 2U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        uint8_t mid_be[2];
        if (mqtt_read_exact_locked(c, mid_be, 2U, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        const uint16_t mid = (uint16_t)(((uint16_t)mid_be[0] << 8) | mid_be[1]);
        if (mid == 0U) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        /* Hold io_lock across inflight unlink (uniform io_lock -> lock order)
         * so a delayed PUBACK cannot race with SEND_NOW registration/write. */
        bk_mqtt_lock(c);
        inflight_ack_locked(c, mid);
        bk_mqtt_unlock(c);
        bk_mqtt_io_unlock(c);
        const xiaotai_mqtt_event_t ev = {
            .kind = XIAOTAI_MQTT_PUBLISHED,
            .message_id = (int32_t)mid,
        };
        mqtt_dispatch_event(c, &ev);
        return 1;
    }

    if (pkt_type == 9U) { /* SUBACK */
        if (pkt_flags != 0U || rem_len < 3U || rem_len > 2U + XIAOTAI_MQTT_SUBSCRIBE_MAX) {
            bk_mqtt_io_unlock(c);
            emit_protocol_error(c, 0);
            return -1;
        }
        uint8_t payload[2U + XIAOTAI_MQTT_SUBSCRIBE_MAX];
        if (mqtt_read_exact_locked(c, payload, rem_len, BK_MQTT_IO_TIMEOUT_MS) != 0) {
            bk_mqtt_io_unlock(c);
            return -1;
        }
        bk_mqtt_io_unlock(c);
        const int32_t mid = (int32_t)(((uint16_t)payload[0] << 8) | payload[1]);
        const size_t ncodes = rem_len - 2U;
        bool valid_codes = (mid != 0);
        for (size_t i = 0U; i < ncodes && valid_codes; ++i) {
            const uint8_t code = payload[2U + i];
            if (code > 2U && code != XIAOTAI_MQTT_REFUSED) valid_codes = false;
        }
        if (!valid_codes) {
            emit_protocol_error(c, mid);
            return -1;
        }
        const xiaotai_mqtt_event_t ev = {
            .kind = XIAOTAI_MQTT_SUBSCRIBED,
            .message_id = mid,
            .granted = payload + 2U,
            .granted_count = ncodes,
        };
        mqtt_dispatch_event(c, &ev);
        return 1;
    }

    if (pkt_type == 13U) { /* PINGRESP */
        bk_mqtt_io_unlock(c);
        if (pkt_flags != 0U || rem_len != 0U) {
            emit_protocol_error(c, 0);
            return -1;
        }
        return MQTT_RX_PINGRESP;
    }

    bk_mqtt_io_unlock(c);
    emit_protocol_error(c, 0);
    return -1;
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
            mqtt_dispatch_event(c, &ev);
        }

        if (!connected) {
            if (c->reconnect_disabled && dialed_once) {
                (void)xiaotai_task_wait_notify(50U);
                continue;
            }
            dialed_once = true;
            xiaotai_mqtt_error_t ekind = XIAOTAI_MQTT_ERROR_TRANSPORT;
            int32_t edetail = 0;
            if (dial_broker(c, &ekind, &edetail)) {
                ka = (mqtt_keepalive_t){.deadline_us = xiaotai_time_us() + interval_us};
                const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_CONNECTED};
                mqtt_dispatch_event(c, &ev);
            } else {
                bk_mqtt_lock(c);
                ++c->stats.errors;
                bk_mqtt_unlock(c);
                const xiaotai_mqtt_event_t ev = {
                    .kind = XIAOTAI_MQTT_ERROR,
                    .error = ekind,
                    .detail = edetail,
                };
                mqtt_dispatch_event(c, &ev);
                if (!c->reconnect_disabled) {
                    (void)xiaotai_task_wait_notify(c->cfg.value.reconnect_ms ? c->cfg.value.reconnect_ms : 3000U);
                }
            }
            continue;
        }

        if (!mqtt_keepalive_tick(c, &ka, interval_us) || !drain_outbox_once(c)) {
            empty_read_streak = 0U;
            close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            mqtt_dispatch_event(c, &ev);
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
            close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            mqtt_dispatch_event(c, &ev);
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
            close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            mqtt_dispatch_event(c, &ev);
            continue;
        }
        if (ready == 0) {
            empty_read_streak = 0U;
            continue;
        }

        const int pkt_rc = handle_inbound_packet(c);
        if (pkt_rc == MQTT_RX_PINGRESP && xiaotai_time_us() < ka.deadline_us) {
            ka.awaiting_response = false;
        }
        if (pkt_rc < 0) {
            empty_read_streak = 0U;
            close_socket(c);
            bk_mqtt_lock(c);
            ++c->stats.disconnects;
            bk_mqtt_unlock(c);
            const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
            mqtt_dispatch_event(c, &ev);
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
                close_socket(c);
                bk_mqtt_lock(c);
                ++c->stats.disconnects;
                bk_mqtt_unlock(c);
                const xiaotai_mqtt_event_t ev = {.kind = XIAOTAI_MQTT_DISCONNECTED};
                mqtt_dispatch_event(c, &ev);
                continue;
            } else {
                const uint32_t backoff = bk_sock_retry_backoff_ms(empty_read_streak);
                (void)xiaotai_task_wait_notify(backoff > 0U ? backoff : 1U);
            }
        } else {
            empty_read_streak = 0U;
        }
    }

    close_socket(c);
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
    /* Release c->lock around close_socket() to respect io_lock -> lock ordering. */
    bk_mqtt_unlock(c);
    close_socket(c);
    bk_mqtt_lock(c);
    clear_outbox_locked(c);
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
    clear_outbox_locked(client);
    bk_mqtt_unlock(client);

    mqtt_stop_deinit(&client->stop);
    xiaotai_mutex_deinit(&client->io_lock);
    xiaotai_mutex_deinit(&client->lock);
    xiaotai_mem_free(client->rx_buf);
    mqtt_port_config_clear(&client->cfg);
    xiaotai_mem_free(client);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_mqtt_subscribe(xiaotai_mqtt_t *client, const xiaotai_mqtt_topic_t *topics,
                                     size_t count, int32_t *message_id)
{
    if (message_id) *message_id = 0;
    if (!client || !mqtt_port_topics_valid(topics, count)) return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0U; i < count; ++i) {
        if (topics[i].qos >= 2U) return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || client->stop_requested || !client->stats.connected) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    uint16_t mid = 0U;
    if (!alloc_packet_id_locked(client, &mid)) {
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }
    bk_mqtt_unlock(client);

    size_t rem = 2U;
    for (size_t i = 0U; i < count; ++i) rem += 2U + strlen(topics[i].topic) + 1U;
    uint8_t hdr[5];
    hdr[0] = 0x82U;
    const size_t hlen = 1U + encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, hlen + rem);
    if (!pkt) return XIAOTAI_ERR_NO_MEM;

    size_t pos = 0U;
    memcpy(pkt + pos, hdr, hlen);
    pos += hlen;
    pkt[pos++] = (uint8_t)(mid >> 8);
    pkt[pos++] = (uint8_t)(mid & 0xFFU);
    for (size_t i = 0U; i < count; ++i) {
        const size_t tlen = strlen(topics[i].topic);
        pkt[pos++] = (uint8_t)(tlen >> 8);
        pkt[pos++] = (uint8_t)(tlen & 0xFFU);
        memcpy(pkt + pos, topics[i].topic, tlen);
        pos += tlen;
        pkt[pos++] = topics[i].qos;
    }

    bk_mqtt_io_lock(client);
    bk_mqtt_lock(client);
    const bool ready = (client->stop.phase == MQTT_STARTED && !client->stop_requested &&
                        client->stats.connected);
    bk_mqtt_unlock(client);
    int rc = -2;
    if (ready && client->fd >= 0) {
        rc = mqtt_write_raw_locked(client, pkt, pos, BK_MQTT_IO_TIMEOUT_MS);
    }
    bk_mqtt_io_unlock(client);
    xiaotai_mem_free(pkt);

    if (rc == -2) return XIAOTAI_ERR_INVALID_STATE;
    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id) *message_id = (int32_t)mid;
    return XIAOTAI_OK;
}

static size_t build_publish_packet(uint8_t *dst, const char *topic, size_t tlen, const void *data,
                                   size_t size, uint8_t qos, uint16_t mid)
{
    const size_t rem = 2U + tlen + (qos > 0U ? 2U : 0U) + size;
    uint8_t hdr[5];
    hdr[0] = (uint8_t)(0x30U | ((qos & 3U) << 1));
    const size_t hlen = 1U + encode_varint(hdr + 1U, rem);
    size_t pos = 0U;
    memcpy(dst + pos, hdr, hlen);
    pos += hlen;
    dst[pos++] = (uint8_t)(tlen >> 8);
    dst[pos++] = (uint8_t)(tlen & 0xFFU);
    memcpy(dst + pos, topic, tlen);
    pos += tlen;
    if (qos > 0U) {
        dst[pos++] = (uint8_t)(mid >> 8);
        dst[pos++] = (uint8_t)(mid & 0xFFU);
    }
    if (size > 0U) {
        memcpy(dst + pos, data, size);
        pos += size;
    }
    return pos;
}

xiaotai_err_t xiaotai_mqtt_publish(xiaotai_mqtt_t *client, const char *topic, const void *data,
                                   size_t size, uint8_t qos, xiaotai_mqtt_send_t send,
                                   int32_t *message_id)
{
    if (message_id) *message_id = 0;
    size_t packet_bytes = 0U;
    if (!client || !mqtt_port_publish_size(topic, data, size, qos, send, &packet_bytes)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (qos >= 2U) return XIAOTAI_ERR_NOT_SUPPORTED;

    const size_t tlen = strlen(topic);
    const size_t rem = 2U + tlen + (qos > 0U ? 2U : 0U) + size;
    uint8_t hdr_probe[4];
    const size_t total_len = 1U + encode_varint(hdr_probe, rem) + rem;

    if (send == XIAOTAI_MQTT_SEND_QUEUED) {
        bk_mqtt_lock(client);
        if (client->stop.phase != MQTT_STARTED || client->stop_requested || !client->stats.connected) {
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_INVALID_STATE;
        }
        if (total_len > client->outbox_limit ||
            client->outbox_bytes > client->outbox_limit - total_len) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_NO_MEM;
        }
        mqtt_outbox_item_t *it =
            (mqtt_outbox_item_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*it) + total_len);
        if (!it) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            return XIAOTAI_ERR_NO_MEM;
        }
        uint16_t mid = 0U;
        if (qos > 0U && !alloc_packet_id_locked(client, &mid)) {
            ++client->stats.outbox_full;
            bk_mqtt_unlock(client);
            xiaotai_mem_free(it);
            return XIAOTAI_ERR_NO_MEM;
        }
        it->next = NULL;
        it->msg_id = mid;
        it->qos = qos;
        it->len = build_publish_packet(it->data, topic, tlen, data, size, qos, mid);
        if (client->outbox_tail) client->outbox_tail->next = it;
        else client->outbox_head = it;
        client->outbox_tail = it;
        client->outbox_bytes += it->len;
        if (client->owner_running) xiaotai_task_notify(&client->owner_task);
        bk_mqtt_unlock(client);

        if (message_id && qos > 0U) *message_id = (int32_t)mid;
        return XIAOTAI_OK;
    }

    /* XIAOTAI_MQTT_SEND_NOW: write synchronously under io_lock.
     * For QoS 1, reserve outbox budget and register the inflight slot under
     * io_lock -> lock BEFORE writing to the socket so a fast PUBACK can never
     * beat registration and concurrent writers cannot exhaust outbox after a
     * wire send; roll back the slot if the write fails. */
    mqtt_outbox_item_t *retained =
        (mqtt_outbox_item_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*retained) + total_len);
    if (!retained) {
        bk_mqtt_lock(client);
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        return XIAOTAI_ERR_NO_MEM;
    }

    bk_mqtt_io_lock(client);
    bk_mqtt_lock(client);
    if (client->stop.phase != MQTT_STARTED || client->stop_requested ||
        !client->stats.connected || client->fd < 0) {
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (qos == 1U &&
        (total_len > client->outbox_limit ||
         client->outbox_bytes > client->outbox_limit - total_len)) {
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_NO_MEM;
    }

    uint16_t mid = 0U;
    if (qos > 0U && !alloc_packet_id_locked(client, &mid)) {
        ++client->stats.outbox_full;
        bk_mqtt_unlock(client);
        bk_mqtt_io_unlock(client);
        xiaotai_mem_free(retained);
        return XIAOTAI_ERR_NO_MEM;
    }
    retained->next = NULL;
    retained->msg_id = mid;
    retained->qos = qos;
    retained->len = build_publish_packet(retained->data, topic, tlen, data, size, qos, mid);

    if (qos == 1U) {
        client->outbox_bytes += retained->len;
        inflight_append_locked(client, retained);
    }
    bk_mqtt_unlock(client);

    /* io_lock remains held across write: handle_inbound_packet cannot remove
     * retained before we release io_lock. */
    const int rc = mqtt_write_raw_locked(client, retained->data, retained->len, BK_MQTT_IO_TIMEOUT_MS);

    bk_mqtt_lock(client);
    if (rc == 0) {
        ++client->stats.published;
        if (qos == 1U) retained = NULL; /* Owned by inflight list until PUBACK/stop. */
    } else {
        ++client->stats.publish_failures;
        if (qos == 1U) {
            /* Roll back exact pre-reserved node by pointer on wire write failure. */
            if (inflight_remove_ptr_locked(client, retained)) retained = NULL;
        }
    }
    bk_mqtt_unlock(client);
    bk_mqtt_io_unlock(client);
    xiaotai_mem_free(retained);

    if (rc != 0) return XIAOTAI_FAIL;
    if (message_id && qos > 0U) *message_id = (int32_t)mid;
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
