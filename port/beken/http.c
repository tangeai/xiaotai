// SPDX-License-Identifier: MIT
/* xiaotai/port/http.h on Beken BK7258 (lwIP TCP sockets + mbedTLS 3.5.2),
 * reusing port/common/http_rules.c for URL/header/body/timeout policy. */
#include "xiaotai/port/http.h"
#include "bk_internal.h"
#include "http_rules.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BK_HTTP_DEFAULT_RX 1024U
#define BK_HTTP_DEFAULT_TX 512U

struct xiaotai_http {
    xiaotai_http_options_t opts;
    int fd;
    bool tls_active;
    bool connected;
    http_origin_t origin;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    atomic_bool busy;
    atomic_bool cancel;
};

static xiaotai_http_stats_t s_stats;

static uint32_t elapsed_ms(int64_t start_us)
{
    const int64_t dt = xiaotai_time_us() - start_us;
    return dt > 0 ? (uint32_t)(dt / 1000) : 0U;
}

static void drop_connection(xiaotai_http_t *c)
{
    if (c->tls_active) {
        (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        c->tls_active = false;
    }
    if (c->fd >= 0) {
        lwip_close(c->fd);
        c->fd = -1;
    }
    c->connected = false;
}

static int tls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    xiaotai_http_t *c = (xiaotai_http_t *)ctx;
    const ssize_t n = lwip_send(c->fd, buf, len, 0);
    if (n >= 0) return (int)n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_WRITE : -1;
}

static int tls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    xiaotai_http_t *c = (xiaotai_http_t *)ctx;
    const ssize_t n = lwip_recv(c->fd, buf, len, 0);
    if (n >= 0) return (int)n;
    return (errno == EAGAIN || errno == EWOULDBLOCK) ? MBEDTLS_ERR_SSL_WANT_READ : -1;
}

static void set_socket_timeout(int fd, uint32_t ms)
{
    struct timeval tv = {.tv_sec = (time_t)(ms / 1000U), .tv_usec = (suseconds_t)((ms % 1000U) * 1000U)};
    (void)lwip_setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static xiaotai_err_t transport_send_all(xiaotai_http_t *c, const uint8_t *data, size_t len,
                                        uint32_t timeout_ms, int32_t *plat_err)
{
    set_socket_timeout(c->fd, timeout_ms);
    size_t sent = 0U;
    while (sent < len) {
        if (atomic_load_explicit(&c->cancel, memory_order_acquire)) return XIAOTAI_ERR_INVALID_STATE;
        int n;
        if (c->tls_active) {
            n = mbedtls_ssl_write(&c->ssl, data + sent, len - sent);
            if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) continue;
        } else {
            n = (int)lwip_send(c->fd, data + sent, len - sent, 0);
        }
        if (n <= 0) {
            if (plat_err) *plat_err = c->tls_active ? n : errno;
            return (errno == EAGAIN || errno == EWOULDBLOCK) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
        }
        sent += (size_t)n;
    }
    return XIAOTAI_OK;
}

static int transport_recv_some(xiaotai_http_t *c, uint8_t *buf, size_t cap,
                               uint32_t timeout_ms, int32_t *plat_err)
{
    set_socket_timeout(c->fd, timeout_ms);
    if (atomic_load_explicit(&c->cancel, memory_order_acquire)) return -2;
    int n;
    if (c->tls_active) {
        n = mbedtls_ssl_read(&c->ssl, buf, cap);
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
    } else {
        n = (int)lwip_recv(c->fd, buf, cap, 0);
    }
    if (n < 0 && plat_err) *plat_err = c->tls_active ? n : errno;
    return n;
}

static const char *method_name(xiaotai_http_method_t m)
{
    switch (m) {
    case XIAOTAI_HTTP_GET: return "GET";
    case XIAOTAI_HTTP_POST: return "POST";
    case XIAOTAI_HTTP_PUT: return "PUT";
    case XIAOTAI_HTTP_DELETE: return "DELETE";
    default: return "GET";
    }
}

static const char *url_path(const char *url)
{
    const char *scheme = strstr(url, "://");
    const char *slash = scheme ? strchr(scheme + 3, '/') : NULL;
    return slash ? slash : "/";
}

xiaotai_err_t xiaotai_http_create(const xiaotai_http_options_t *options, xiaotai_http_t **client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    *client = NULL;
    xiaotai_http_t *c = (xiaotai_http_t *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*c));
    if (!c) return XIAOTAI_ERR_NO_MEM;
    if (options) {
        c->opts = *options;
    }
    if (c->opts.rx_buffer_bytes == 0U) c->opts.rx_buffer_bytes = BK_HTTP_DEFAULT_RX;
    if (c->opts.tx_buffer_bytes == 0U) c->opts.tx_buffer_bytes = BK_HTTP_DEFAULT_TX;
    c->fd = -1;
    *client = c;
    return XIAOTAI_OK;
}

void xiaotai_http_destroy(xiaotai_http_t *client)
{
    if (!client) return;
    drop_connection(client);
    xiaotai_mem_free(client);
}

bool xiaotai_http_idle_connection(xiaotai_http_t *client)
{
    if (!client || !client->connected || client->fd < 0) return false;
    uint8_t probe = 0U;
    const ssize_t r = lwip_recv(client->fd, &probe, 1U, MSG_PEEK | MSG_DONTWAIT);
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return true;
    drop_connection(client);
    return false;
}

void xiaotai_http_close(xiaotai_http_t *client)
{
    if (client) drop_connection(client);
}

void xiaotai_http_cancel(xiaotai_http_t *client)
{
    if (client) atomic_store_explicit(&client->cancel, true, memory_order_release);
}

void xiaotai_http_stats(xiaotai_http_stats_t *stats)
{
    if (stats) *stats = s_stats;
}

static xiaotai_err_t open_connection(xiaotai_http_t *c, const http_origin_t *origin,
                                     uint32_t timeout_ms, xiaotai_http_response_t *resp)
{
    const int64_t t_res = xiaotai_time_us();
    resp->stage = XIAOTAI_HTTP_STAGE_RESOLVE;
    char port_str[8];
    (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned)origin->port);

    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    if (lwip_getaddrinfo(origin->host, port_str, &hints, &res) != 0 || !res) {
        resp->platform_error = errno;
        return XIAOTAI_FAIL;
    }
    resp->timing.resolve_ms = elapsed_ms(t_res);

    const int64_t t_conn = xiaotai_time_us();
    resp->stage = XIAOTAI_HTTP_STAGE_CONNECT;
    c->fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        resp->platform_error = errno;
        lwip_freeaddrinfo(res);
        return XIAOTAI_FAIL;
    }
    set_socket_timeout(c->fd, timeout_ms);
    if (c->opts.no_delay) {
        int one = 1;
        (void)lwip_setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    if (lwip_connect(c->fd, res->ai_addr, res->ai_addrlen) != 0) {
        resp->platform_error = errno;
        lwip_freeaddrinfo(res);
        drop_connection(c);
        return XIAOTAI_FAIL;
    }
    lwip_freeaddrinfo(res);

    if (origin->tls) {
        mbedtls_ssl_init(&c->ssl);
        mbedtls_ssl_config_init(&c->conf);
        mbedtls_ctr_drbg_init(&c->drbg);
        mbedtls_entropy_init(&c->entropy);
        c->tls_active = true;

        int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                       (const unsigned char *)"xt_http", 7U);
        if (rc == 0) {
            rc = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        }
        if (rc == 0) {
            mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
            rc = mbedtls_ssl_setup(&c->ssl, &c->conf);
        }
        if (rc == 0) rc = mbedtls_ssl_set_hostname(&c->ssl, origin->host);
        if (rc == 0) {
            mbedtls_ssl_set_bio(&c->ssl, c, tls_bio_send, tls_bio_recv, NULL);
            do {
                rc = mbedtls_ssl_handshake(&c->ssl);
            } while (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE);
        }
        if (rc != 0) {
            resp->platform_error = rc;
            drop_connection(c);
            return XIAOTAI_FAIL;
        }
    }

    resp->timing.connect_ms = elapsed_ms(t_conn);
    c->origin = *origin;
    c->connected = true;
    ++s_stats.connections;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_http_perform(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                   xiaotai_http_response_t *response)
{
    if (!client || !request || !response) return XIAOTAI_ERR_INVALID_ARG;
    http_rules_reset(response);

    http_origin_t origin = {0};
    xiaotai_err_t err = http_rules_validate(request, response, &origin);
    if (err != XIAOTAI_OK) return err;

    if (atomic_exchange_explicit(&client->busy, true, memory_order_acq_rel)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    atomic_store_explicit(&client->cancel, false, memory_order_release);

    if (request->cancelled && request->cancelled(request->cancel_ctx)) {
        ++s_stats.cancelled;
        atomic_store_explicit(&client->busy, false, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    const int64_t t_total = xiaotai_time_us();
    ++s_stats.requests;

    if (client->connected && http_rules_same_origin(&client->origin, &origin) &&
        xiaotai_http_idle_connection(client)) {
        response->reused = true;
        ++s_stats.reused;
    } else {
        drop_connection(client);
        err = open_connection(client, &origin, http_rules_io_budget(request, 0U), response);
        if (err != XIAOTAI_OK) goto done;
    }

    /* Send HTTP/1.1 request head + optional body. */
    const int64_t t_send = xiaotai_time_us();
    response->stage = XIAOTAI_HTTP_STAGE_SEND;
    char head[1024];
    const size_t body_len = request->source ? request->source_size : request->body_size;
    int off = snprintf(head, sizeof(head), "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: %s\r\n",
                       method_name(request->method), url_path(request->url), origin.host,
                       request->keep_alive ? "keep-alive" : "close");
    if (off < 0 || (size_t)off >= sizeof(head)) {
        err = XIAOTAI_ERR_INVALID_SIZE;
        goto done;
    }
    for (size_t i = 0U; i < request->header_count; ++i) {
        int added = snprintf(head + off, sizeof(head) - (size_t)off, "%s: %s\r\n",
                             request->headers[i].name, request->headers[i].value);
        if (added < 0 || (size_t)(off + added) >= sizeof(head)) {
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
        off += added;
    }
    if (body_len > 0U || request->method == XIAOTAI_HTTP_POST || request->method == XIAOTAI_HTTP_PUT) {
        int added = snprintf(head + off, sizeof(head) - (size_t)off, "Content-Length: %zu\r\n", body_len);
        if (added < 0 || (size_t)(off + added) >= sizeof(head)) {
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
        off += added;
    }
    if ((size_t)off + 2U >= sizeof(head)) {
        err = XIAOTAI_ERR_INVALID_SIZE;
        goto done;
    }
    head[off++] = '\r';
    head[off++] = '\n';

    err = transport_send_all(client, (const uint8_t *)head, (size_t)off,
                             http_rules_io_budget(request, elapsed_ms(t_total)), &response->platform_error);
    if (err != XIAOTAI_OK) goto done;

    if (request->source) {
        uint8_t chunk[HTTP_CHUNK_MAX];
        size_t rem = request->source_size;
        while (rem > 0U) {
            size_t produced = 0U;
            err = http_rules_source(request, chunk, rem, &produced);
            if (err != XIAOTAI_OK) goto done;
            err = transport_send_all(client, chunk, produced,
                                     http_rules_io_budget(request, elapsed_ms(t_total)),
                                     &response->platform_error);
            if (err != XIAOTAI_OK) goto done;
            rem -= produced;
        }
    } else if (request->body && request->body_size > 0U) {
        err = transport_send_all(client, (const uint8_t *)request->body, request->body_size,
                                 http_rules_io_budget(request, elapsed_ms(t_total)),
                                 &response->platform_error);
        if (err != XIAOTAI_OK) goto done;
    }
    response->timing.send_ms = elapsed_ms(t_send);

    /* Receive HTTP/1.1 status line, headers, and body. */
    const int64_t t_wait = xiaotai_time_us();
    response->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    uint8_t rx[1024];
    size_t rx_len = 0U;
    bool head_done = false;
    bool peer_closes = false;
    int64_t t_recv = 0;

    while (!head_done) {
        const uint32_t budget = http_rules_io_budget(request, elapsed_ms(t_total));
        if (budget == 0U) {
            err = XIAOTAI_ERR_TIMEOUT;
            goto done;
        }
        const int n = transport_recv_some(client, rx + rx_len, sizeof(rx) - 1U - rx_len,
                                          budget, &response->platform_error);
        if (n == -2) {
            err = XIAOTAI_ERR_INVALID_STATE;
            goto done;
        }
        if (n <= 0) {
            response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            err = (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
            goto done;
        }
        if (rx_len == 0U) {
            t_recv = xiaotai_time_us();
            response->timing.wait_ms = elapsed_ms(t_wait);
        }
        rx_len += (size_t)n;
        rx[rx_len] = '\0';
        char *sep = strstr((char *)rx, "\r\n\r\n");
        if (sep) {
            *sep = '\0';
            char *line = (char *)rx;
            char *crlf = strstr(line, "\r\n");
            if (crlf) *crlf = '\0';
            const char *sp = strchr(line, ' ');
            response->status = sp ? atoi(sp + 1) : 0;
            if (crlf) {
                line = crlf + 2;
                while (line && *line) {
                    char *next = strstr(line, "\r\n");
                    if (next) *next = '\0';
                    char *colon = strchr(line, ':');
                    if (colon) {
                        *colon++ = '\0';
                        while (*colon == ' ' || *colon == '\t') ++colon;
                        http_rules_header(response, line, colon, &peer_closes);
                    }
                    line = next ? next + 2 : NULL;
                }
            }
            const size_t consumed_head = (size_t)((uint8_t *)(sep + 4) - rx);
            const size_t extra = rx_len - consumed_head;
            if (extra > 0U) {
                err = http_rules_consume(response, rx + consumed_head, extra);
                if (err != XIAOTAI_OK) goto done;
            }
            head_done = true;
        } else if (rx_len >= sizeof(rx) - 1U) {
            response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
    }

    while (response->content_length < 0 || (int64_t)response->size < response->content_length) {
        const uint32_t budget = http_rules_io_budget(request, elapsed_ms(t_total));
        if (budget == 0U) {
            err = XIAOTAI_ERR_TIMEOUT;
            goto done;
        }
        const int n = transport_recv_some(client, rx, sizeof(rx), budget, &response->platform_error);
        if (n == -2) {
            err = XIAOTAI_ERR_INVALID_STATE;
            goto done;
        }
        if (n == 0) {
            if (response->content_length >= 0 && (int64_t)response->size < response->content_length) {
                response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED;
                err = XIAOTAI_FAIL;
                goto done;
            }
            peer_closes = true;
            break;
        }
        if (n < 0) {
            response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY;
            err = (errno == EAGAIN || errno == EWOULDBLOCK) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL;
            goto done;
        }
        err = http_rules_consume(response, rx, (size_t)n);
        if (err != XIAOTAI_OK) goto done;
    }

    response->timing.receive_ms = t_recv ? elapsed_ms(t_recv) : 0U;
    response->stage = XIAOTAI_HTTP_STAGE_DONE;
    err = XIAOTAI_OK;

done:
    response->timing.total_ms = elapsed_ms(t_total);
    if (err == XIAOTAI_OK && request->keep_alive && !peer_closes && !response->redirect) {
        response->kept = true;
    } else {
        drop_connection(client);
    }

    if (err == XIAOTAI_OK) ++s_stats.completed;
    else if (err == XIAOTAI_ERR_TIMEOUT) ++s_stats.timeouts;
    else if (err == XIAOTAI_ERR_INVALID_SIZE) ++s_stats.oversize;
    else if (err == XIAOTAI_ERR_INVALID_STATE) ++s_stats.cancelled;
    else ++s_stats.failed;

    atomic_store_explicit(&client->busy, false, memory_order_release);
    return err;
}
