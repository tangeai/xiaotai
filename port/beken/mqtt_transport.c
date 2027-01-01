// SPDX-License-Identifier: MIT
/* Socket and TLS I/O, broker connection and MQTT CONNECT handshake. */
#include "mqtt_internal.h"
#include "bk_internal.h"
#include "bk_sock_err.h"
#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
_Static_assert(O_NONBLOCK == 1, "lwIP O_NONBLOCK must be 1; do not include <fcntl.h>");
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* MUST be called with neither io_lock nor lock held. */
void bk_mqtt_close_socket(xiaotai_mqtt_t *c)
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
int bk_mqtt_write_raw_locked(xiaotai_mqtt_t *c, const uint8_t *buf, size_t len, uint32_t timeout_ms)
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
                if (wr == 0) c->last_sock_err = ETIMEDOUT;
                if (wr == -2) c->last_sock_err = EINTR;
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
                    if (wr == 0) c->last_sock_err = ETIMEDOUT;
                    if (wr == -2) c->last_sock_err = EINTR;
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
int bk_mqtt_read_some_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms)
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
                if (wr == -2) c->last_sock_err = EINTR;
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
                    if (wr == -2) c->last_sock_err = EINTR;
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
int bk_mqtt_read_exact_locked(xiaotai_mqtt_t *c, uint8_t *buf, size_t len, uint32_t timeout_ms)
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
        const int n = bk_mqtt_read_some_locked(c, buf + got, len - got, rem_ms);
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

bool bk_mqtt_dial_broker(xiaotai_mqtt_t *c, xiaotai_mqtt_error_t *err_kind, int32_t *err_detail)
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
    const int gai_err = lwip_getaddrinfo(host, port_str, &hints, &res);
    if (gai_err != 0 || !res) {
        bk_tls_ca_release(ca_ref);
        *err_detail = gai_err != 0 ? gai_err : EAI_FAIL;
        return false;
    }

    bk_mqtt_io_lock(c);
    c->fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        *err_detail = bk_sock_setup_error("socket", c->fd, errno);
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        return false;
    }
    const int flags = lwip_fcntl(c->fd, F_GETFL, 0);
    if (flags < 0 || lwip_fcntl(c->fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        *err_detail = bk_sock_setup_error("fcntl", c->fd, errno);
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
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
                *err_detail = c->last_sock_err;
            }
        } else {
            *err_detail = check_err;
        }
    }
    lwip_freeaddrinfo(res);
    if (crc != 0) {
        bk_tls_ca_release(ca_ref);
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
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
                        if (wr == -2) c->last_sock_err = EINTR;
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
            bk_mqtt_close_socket(c);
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
    const size_t hdr_len = 1U + bk_mqtt_encode_varint(hdr + 1U, rem);
    uint8_t *pkt = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, hdr_len + rem);
    if (!pkt) {
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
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

    const int wrc = bk_mqtt_write_raw_locked(c, pkt, pos, BK_MQTT_IO_TIMEOUT_MS);
    xiaotai_mem_free(pkt);
    if (wrc != 0) {
        *err_detail = c->last_sock_err ? c->last_sock_err : ECONNRESET;
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
        return false;
    }

    uint8_t connack[4] = {0};
    if (bk_mqtt_read_exact_locked(c, connack, sizeof(connack), BK_MQTT_IO_TIMEOUT_MS) != 0) {
        *err_detail = c->last_sock_err ? c->last_sock_err : ECONNRESET;
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
        return false;
    }
    if (connack[0] != 0x20U || connack[1] != 0x02U) {
        *err_kind = XIAOTAI_MQTT_ERROR_PROTOCOL;
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
        return false;
    }
    if (connack[3] != 0x00U) {
        *err_kind = XIAOTAI_MQTT_ERROR_REFUSED;
        *err_detail = (int32_t)connack[3];
        bk_mqtt_io_unlock(c);
        bk_mqtt_close_socket(c);
        return false;
    }

    bk_mqtt_lock(c);
    c->stats.connected = true;
    ++c->stats.connects;
    bk_mqtt_requeue_inflight_locked(c);
    bk_mqtt_unlock(c);
    bk_mqtt_io_unlock(c);
    return true;
}
