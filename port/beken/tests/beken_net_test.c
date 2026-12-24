// SPDX-License-Identifier: MIT
/* Host loopback TCP/UDP unit tests for port/beken/http.c, port/beken/mqtt.c,
 * port/beken/tls_ca.c, and port/beken/clock.c under ASan + UBSan:
 *   - HTTP: Content-Length, truncated Content-Length, Transfer-Encoding: chunked
 *     (split reads + extensions + trailers), truncated chunked, timeout, cancel,
 *     TLS missing CA -> NOT_SUPPORTED, TLS CA verify + handshake timeout.
 *   - MQTT: mqtts:// CA enforcement, CONNECT/CONNACK, SUBSCRIBE/SUBACK dispatch,
 *     fragmented inbound QoS1 PUBLISH + automatic PUBACK, async SEND_QUEUED
 *     outbox draining & outbox_limit_bytes NO_MEM, concurrent TLS SEND_NOW +
 *     disconnect/stop UAF stress test.
 *   - Clock: background clock_service_start() lifecycle + wall-clock sync. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "wifi_bk.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"

#include <driver/aon_rtc.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>

void clock_bk_test_shutdown(void);

/* ------------------------------------------- mock mbedTLS + AON RTC + rand */

#define MOCK_TLS_LIVE_MAGIC 0x544C534DU

static struct {
    atomic_int ca_parse_calls;
    atomic_int ca_chain_calls;
    atomic_int authmode_required_calls;
    atomic_bool stall_handshake;
    atomic_int uaf_faults;
    atomic_int concurrent_ssl_faults;
    atomic_bool ssl_in_use;
    int64_t rtc_unix_ms;
} s_tls;

uint32_t xiaotai_random(void) { return 0xCAFEBABEU; }

uint64_t bk_aon_rtc_get_us(void) { return (uint64_t)xiaotai_time_us(); }

bk_err_t bk_rtc_gettimeofday(struct timeval *tv, void *ptz)
{
    (void)ptz;
    tv->tv_sec = (time_t)(s_tls.rtc_unix_ms / 1000);
    tv->tv_usec = (suseconds_t)((s_tls.rtc_unix_ms % 1000) * 1000);
    return BK_OK;
}

bk_err_t bk_rtc_settimeofday(const struct timeval *tv, const struct timezone *tz)
{
    (void)tz;
    s_tls.rtc_unix_ms = (int64_t)tv->tv_sec * 1000 + (int64_t)tv->tv_usec / 1000;
    return BK_OK;
}

void mbedtls_x509_crt_init(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); crt->initialized = 1; }
void mbedtls_x509_crt_free(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); }
int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen)
{
    atomic_fetch_add(&s_tls.ca_parse_calls, 1);
    if (!buf || buflen < 10U || buf[buflen - 1U] != '\0') return -1;
    chain->parsed_ok = 1;
    chain->last_len = buflen;
    return 0;
}

void mbedtls_entropy_init(mbedtls_entropy_context *ctx) { ctx->initialized = 1; }
void mbedtls_entropy_free(mbedtls_entropy_context *ctx) { ctx->initialized = 0; }
int mbedtls_entropy_func(void *data, unsigned char *output, size_t len)
{
    (void)data;
    memset(output, 0x42, len);
    return 0;
}

void mbedtls_ctr_drbg_init(mbedtls_ctr_drbg_context *ctx) { ctx->initialized = 1; }
void mbedtls_ctr_drbg_free(mbedtls_ctr_drbg_context *ctx) { ctx->initialized = 0; }
int mbedtls_ctr_drbg_seed(mbedtls_ctr_drbg_context *ctx,
                          int (*f_entropy)(void *, unsigned char *, size_t),
                          void *p_entropy, const unsigned char *custom, size_t len)
{
    (void)ctx; (void)f_entropy; (void)p_entropy; (void)custom; (void)len;
    return 0;
}
int mbedtls_ctr_drbg_random(void *p_rng, unsigned char *output, size_t output_len)
{
    (void)p_rng;
    memset(output, 0x55, output_len);
    return 0;
}

void mbedtls_ssl_init(mbedtls_ssl_context *ssl)
{
    memset(ssl, 0, sizeof(*ssl));
    ssl->initialized = 1;
    ssl->magic = MOCK_TLS_LIVE_MAGIC;
}
void mbedtls_ssl_free(mbedtls_ssl_context *ssl)
{
    if (atomic_exchange(&s_tls.ssl_in_use, true)) {
        atomic_fetch_add(&s_tls.concurrent_ssl_faults, 1);
    }
    ssl->magic = 0xDEADDEAD;
    ssl->initialized = 0;
    atomic_store(&s_tls.ssl_in_use, false);
}
void mbedtls_ssl_config_init(mbedtls_ssl_config *conf) { memset(conf, 0, sizeof(*conf)); conf->initialized = 1; }
void mbedtls_ssl_config_free(mbedtls_ssl_config *conf) { memset(conf, 0, sizeof(*conf)); }
int mbedtls_ssl_config_defaults(mbedtls_ssl_config *conf, int e, int t, int p)
{
    (void)conf; (void)e; (void)t; (void)p;
    return 0;
}
void mbedtls_ssl_conf_ca_chain(mbedtls_ssl_config *conf, mbedtls_x509_crt *ca, void *crl)
{
    (void)crl;
    conf->ca_chain = ca;
    atomic_fetch_add(&s_tls.ca_chain_calls, 1);
}
void mbedtls_ssl_conf_authmode(mbedtls_ssl_config *conf, int authmode)
{
    conf->authmode = authmode;
    if (authmode == MBEDTLS_SSL_VERIFY_REQUIRED) {
        atomic_fetch_add(&s_tls.authmode_required_calls, 1);
    }
}
void mbedtls_ssl_conf_rng(mbedtls_ssl_config *conf,
                          int (*f_rng)(void *, unsigned char *, size_t), void *p_rng)
{
    (void)conf; (void)f_rng; (void)p_rng;
}
int mbedtls_ssl_setup(mbedtls_ssl_context *ssl, const mbedtls_ssl_config *conf)
{
    ssl->conf = conf;
    return 0;
}
int mbedtls_ssl_set_hostname(mbedtls_ssl_context *ssl, const char *hostname)
{
    strncpy(ssl->hostname, hostname, sizeof(ssl->hostname) - 1U);
    return 0;
}
void mbedtls_ssl_set_bio(mbedtls_ssl_context *ssl, void *p_bio, mbedtls_ssl_send_t f_send,
                         mbedtls_ssl_recv_t f_recv, mbedtls_ssl_recv_timeout_t f_recv_timeout)
{
    (void)f_recv_timeout;
    ssl->bio_ctx = p_bio;
    ssl->f_send = f_send;
    ssl->f_recv = f_recv;
}
int mbedtls_ssl_handshake(mbedtls_ssl_context *ssl)
{
    if (ssl->magic != MOCK_TLS_LIVE_MAGIC) {
        atomic_fetch_add(&s_tls.uaf_faults, 1);
        return -1;
    }
    if (atomic_load(&s_tls.stall_handshake)) return MBEDTLS_ERR_SSL_WANT_READ;
    if (!ssl->conf || !ssl->conf->ca_chain || !ssl->conf->ca_chain->parsed_ok ||
        ssl->conf->authmode != MBEDTLS_SSL_VERIFY_REQUIRED) {
        return -0x2700;
    }
    return 0;
}
int mbedtls_ssl_read(mbedtls_ssl_context *ssl, unsigned char *buf, size_t len)
{
    if (atomic_exchange(&s_tls.ssl_in_use, true)) {
        atomic_fetch_add(&s_tls.concurrent_ssl_faults, 1);
    }
    if (ssl->magic != MOCK_TLS_LIVE_MAGIC) {
        atomic_fetch_add(&s_tls.uaf_faults, 1);
        atomic_store(&s_tls.ssl_in_use, false);
        return -1;
    }
    const int n = ssl->f_recv(ssl->bio_ctx, buf, len);
    atomic_store(&s_tls.ssl_in_use, false);
    return n;
}
int mbedtls_ssl_write(mbedtls_ssl_context *ssl, const unsigned char *buf, size_t len)
{
    if (atomic_exchange(&s_tls.ssl_in_use, true)) {
        atomic_fetch_add(&s_tls.concurrent_ssl_faults, 1);
    }
    if (ssl->magic != MOCK_TLS_LIVE_MAGIC) {
        atomic_fetch_add(&s_tls.uaf_faults, 1);
        atomic_store(&s_tls.ssl_in_use, false);
        return -1;
    }
    const int n = ssl->f_send(ssl->bio_ctx, buf, len);
    atomic_store(&s_tls.ssl_in_use, false);
    return n;
}
int mbedtls_ssl_close_notify(mbedtls_ssl_context *ssl)
{
    if (ssl->magic != MOCK_TLS_LIVE_MAGIC) atomic_fetch_add(&s_tls.uaf_faults, 1);
    return 0;
}

/* ------------------------------------------- helper: loopback TCP listener */

static int make_listener(uint16_t *out_port)
{
    int lfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(lfd >= 0);
    int one = 1;
    (void)setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    socklen_t len = sizeof(addr);
    assert(getsockname(lfd, (struct sockaddr *)&addr, &len) == 0);
    assert(listen(lfd, 8) == 0);
    *out_port = ntohs(addr.sin_port);
    return lfd;
}

static void send_all_fd(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

/* ---------------------------------------------------------------- HTTP tests */

typedef struct {
    int lfd;
    int mode;
    xiaotai_signal_t accepted;
    xiaotai_signal_t release_stall;
} http_srv_t;

static void *http_server_thread(void *arg)
{
    http_srv_t *s = (http_srv_t *)arg;
    int cfd = accept(s->lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    xiaotai_signal_give(&s->accepted);

    if (s->mode == 5) {
        /* Mode 5: stall TLS handshake until client times out. */
        (void)xiaotai_signal_take(&s->release_stall, 2000U);
        close(cfd);
        return NULL;
    }

    char req[1024];
    (void)recv(cfd, req, sizeof(req), 0);

    if (s->mode == 0) {
        /* Fixed Content-Length */
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nhello world";
        send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 1) {
        /* Truncated Content-Length */
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 20\r\nConnection: close\r\n\r\nshort";
        send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 2) {
        /* Split Transfer-Encoding: chunked with extension + trailer */
        const char *p1 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5;ext=1\r\nhe";
        const char *p2 = "llo\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n";
        send_all_fd(cfd, p1, strlen(p1));
        xiaotai_delay_ms(10U);
        send_all_fd(cfd, p2, strlen(p2));
    } else if (s->mode == 3) {
        /* Truncated chunked stream (missing terminating 0 chunk) */
        const char *resp = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\nhello\r\n";
        send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 4) {
        /* Stall body until client times out or cancels */
        (void)xiaotai_signal_take(&s->release_stall, 2000U);
    }
    close(cfd);
    return NULL;
}

static void test_http(void)
{
    static const char kTestCa[] = "-----BEGIN CERTIFICATE-----\nMOCKCA\n-----END CERTIFICATE-----\n";
    xiaotai_http_t *cli = NULL;
    assert(xiaotai_http_create(NULL, &cli) == XIAOTAI_OK && cli != NULL);

    /* 1. https:// without CA configured -> XIAOTAI_ERR_NOT_SUPPORTED. */
    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    assert(!xiaotai_bk_tls_has_ca());
    uint8_t body[128] = {0};
    xiaotai_http_request_t req = {
        .method = XIAOTAI_HTTP_GET,
        .url = "https://127.0.0.1:443/test",
        .timeout_ms = 500U,
    };
    xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_NOT_SUPPORTED);

    /* 2. Content-Length complete response. */
    uint16_t port = 0U;
    int lfd = make_listener(&port);
    char url[64];
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/cl", (unsigned)port);

    http_srv_t srv = {.lfd = lfd, .mode = 0};
    assert(xiaotai_signal_init(&srv.accepted) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&srv.release_stall) == XIAOTAI_OK);
    pthread_t tid;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.url = url;
    req.timeout_ms = 2000U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
    assert(resp.status == 200 && resp.content_length == 11 && resp.size == 11U);
    assert(memcmp(body, "hello world", 11U) == 0);
    pthread_join(tid, NULL);

    /* 3. Truncated Content-Length -> FAIL + BODY_TRUNCATED. */
    srv.mode = 1;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
    assert(resp.receive_fault == XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED);
    pthread_join(tid, NULL);

    /* 4. Split Transfer-Encoding: chunked with extension & trailer. */
    srv.mode = 2;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    memset(body, 0, sizeof(body));
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
    assert(resp.status == 200 && resp.content_length == -1 && resp.size == 11U);
    assert(memcmp(body, "hello world", 11U) == 0);
    pthread_join(tid, NULL);

    /* 5. Truncated chunked -> FAIL + BODY_TRUNCATED. */
    srv.mode = 3;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
    assert(resp.receive_fault == XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED);
    pthread_join(tid, NULL);

    /* 6. I/O timeout enforcement. */
    srv.mode = 4;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.timeout_ms = 80U;
    req.io_timeout_ms = 50U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_signal_give(&srv.release_stall);
    pthread_join(tid, NULL);

    /* 7. HTTPS with CA installed: verifies CA parse + authmode REQUIRED + handshake timeout! */
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);
    assert(xiaotai_bk_tls_has_ca());
    snprintf(url, sizeof(url), "https://127.0.0.1:%u/tls", (unsigned)port);
    srv.mode = 0;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.url = url;
    req.timeout_ms = 2000U;
    req.io_timeout_ms = 0U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
    assert(atomic_load(&s_tls.ca_parse_calls) >= 1);
    assert(atomic_load(&s_tls.ca_chain_calls) >= 1);
    assert(atomic_load(&s_tls.authmode_required_calls) >= 1);
    pthread_join(tid, NULL);

    /* 8. HTTPS handshake deadline timeout. */
    atomic_store(&s_tls.stall_handshake, true);
    srv.mode = 5;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.timeout_ms = 80U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_TIMEOUT);
    atomic_store(&s_tls.stall_handshake, false);
    xiaotai_signal_give(&srv.release_stall);
    pthread_join(tid, NULL);

    xiaotai_signal_deinit(&srv.release_stall);
    xiaotai_signal_deinit(&srv.accepted);
    close(lfd);
    xiaotai_http_destroy(cli);
}

/* ---------------------------------------------------------------- MQTT tests */

typedef struct {
    xiaotai_signal_t connected;
    xiaotai_signal_t subscribed;
    xiaotai_signal_t data_done;
    xiaotai_signal_t published;
    int32_t sub_mid;
    uint8_t sub_granted;
    int32_t pub_mid;
    char rx_topic[64];
    uint8_t rx_data[128];
    size_t rx_total;
    int rx_frags;
} mqtt_obs_t;

static void mqtt_handler(void *ctx, const xiaotai_mqtt_event_t *ev)
{
    mqtt_obs_t *o = (mqtt_obs_t *)ctx;
    switch (ev->kind) {
    case XIAOTAI_MQTT_CONNECTED:
        xiaotai_signal_give(&o->connected);
        break;
    case XIAOTAI_MQTT_SUBSCRIBED:
        o->sub_mid = ev->message_id;
        o->sub_granted = ev->granted_count ? ev->granted[0] : 0xFFU;
        xiaotai_signal_give(&o->subscribed);
        break;
    case XIAOTAI_MQTT_DATA:
        ++o->rx_frags;
        if (ev->topic && ev->topic_size < sizeof(o->rx_topic)) {
            memcpy(o->rx_topic, ev->topic, ev->topic_size);
            o->rx_topic[ev->topic_size] = '\0';
        }
        if (ev->data && ev->offset + ev->size <= sizeof(o->rx_data)) {
            memcpy(o->rx_data + ev->offset, ev->data, ev->size);
        }
        if (ev->offset + ev->size == ev->total) {
            o->rx_total = ev->total;
            xiaotai_signal_give(&o->data_done);
        }
        break;
    case XIAOTAI_MQTT_PUBLISHED:
        o->pub_mid = ev->message_id;
        xiaotai_signal_give(&o->published);
        break;
    default:
        break;
    }
}

typedef struct {
    int lfd;
    bool drop_for_uaf;
    atomic_bool saw_puback;
    atomic_int pub_received;
    xiaotai_signal_t stop_sig;
} mqtt_broker_t;

static int recv_exact_fd(int fd, uint8_t *buf, size_t n)
{
    size_t got = 0U;
    while (got < n) {
        ssize_t r = recv(fd, buf + got, n - got, 0);
        if (r <= 0) return -1;
        got += (size_t)r;
    }
    return 0;
}

static void *mqtt_broker_thread(void *arg)
{
    mqtt_broker_t *b = (mqtt_broker_t *)arg;
    int cfd = accept(b->lfd, NULL, NULL);
    if (cfd < 0) return NULL;

    /* 1. Read CONNECT, reply CONNACK(0). */
    uint8_t h[2];
    if (recv_exact_fd(cfd, h, 2U) != 0 || h[0] != 0x10U) { close(cfd); return NULL; }
    uint8_t body[256];
    if (recv_exact_fd(cfd, body, h[1]) != 0) { close(cfd); return NULL; }
    const uint8_t connack[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    send_all_fd(cfd, connack, sizeof(connack));

    if (b->drop_for_uaf) {
        /* Let concurrent SEND_NOW writers hammer for 30ms, then abruptly close. */
        xiaotai_delay_ms(30U);
        close(cfd);
        return NULL;
    }

    for (;;) {
        if (recv_exact_fd(cfd, h, 2U) != 0) break;
        const uint8_t ptype = (uint8_t)(h[0] >> 4);
        const size_t rem = h[1];
        if (rem > sizeof(body) || (rem > 0U && recv_exact_fd(cfd, body, rem) != 0)) break;

        if (ptype == 8U) { /* SUBSCRIBE -> reply SUBACK + push a fragmented QoS1 PUBLISH */
            const uint8_t suback[5] = {0x90U, 0x03U, body[0], body[1], 0x01U};
            send_all_fd(cfd, suback, sizeof(suback));

            /* Send QoS1 PUBLISH on topic "cmd/test" with 40-byte payload (> rx_buffer_bytes=16!). */
            const char *topic = "cmd/test";
            const char *payload = "0123456789abcdefghijklmnopqrstuvwxyzABCD";
            const size_t tlen = strlen(topic);
            const size_t plen = strlen(payload);
            uint8_t pub[128];
            size_t pos = 0U;
            pub[pos++] = 0x32U; /* PUBLISH QoS 1 */
            pub[pos++] = (uint8_t)(2U + tlen + 2U + plen);
            pub[pos++] = 0x00U;
            pub[pos++] = (uint8_t)tlen;
            memcpy(pub + pos, topic, tlen);
            pos += tlen;
            pub[pos++] = 0x00U;
            pub[pos++] = 0x2AU; /* mid = 42 */
            memcpy(pub + pos, payload, plen);
            pos += plen;
            send_all_fd(cfd, pub, pos);
        } else if (ptype == 4U) { /* PUBACK from client for our inbound QoS1 PUBLISH */
            if (rem == 2U && body[0] == 0x00U && body[1] == 0x2AU) {
                atomic_store(&b->saw_puback, true);
            }
        } else if (ptype == 3U) { /* PUBLISH from client (SEND_QUEUED) -> reply PUBACK */
            atomic_fetch_add(&b->pub_received, 1);
            const uint8_t qos = (uint8_t)((h[0] >> 1) & 3U);
            const size_t tlen = ((size_t)body[0] << 8) | body[1];
            if (qos == 1U && 2U + tlen + 2U <= rem) {
                const uint8_t puback[4] = {0x40U, 0x02U, body[2U + tlen], body[3U + tlen]};
                send_all_fd(cfd, puback, sizeof(puback));
            }
        }
    }
    close(cfd);
    return NULL;
}

typedef struct {
    xiaotai_mqtt_t *cli;
    atomic_bool stop;
} writer_arg_t;

static void *mqtt_writer_thread(void *arg)
{
    writer_arg_t *w = (writer_arg_t *)arg;
    const char payload[] = "stress-tls-write";
    while (!atomic_load(&w->stop)) {
        (void)xiaotai_mqtt_publish(w->cli, "t/stress", payload, sizeof(payload) - 1U, 0U,
                                   XIAOTAI_MQTT_SEND_NOW, NULL);
        xiaotai_delay_ms(1U);
    }
    return NULL;
}

static void test_mqtt(void)
{
    static const char kTestCa[] = "-----BEGIN CERTIFICATE-----\nMOCKCA\n-----END CERTIFICATE-----\n";

    /* 1. mqtts:// without CA -> XIAOTAI_ERR_NOT_SUPPORTED. */
    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    mqtt_obs_t obs = {0};
    xiaotai_mqtt_config_t tls_cfg = {
        .uri = "mqtts://127.0.0.1:8883",
        .client_id = "xt_tls_test",
        .handler = mqtt_handler,
        .ctx = &obs,
    };
    xiaotai_mqtt_t *cli = NULL;
    assert(xiaotai_mqtt_create(&tls_cfg, &cli) == XIAOTAI_ERR_NOT_SUPPORTED && cli == NULL);

    /* 2. Full MQTT 3.1.1 flow: CONNECT -> SUBACK -> fragmented QoS1 PUBLISH -> PUBACK -> async SEND_QUEUED. */
    uint16_t port = 0U;
    int lfd = make_listener(&port);
    mqtt_broker_t broker = {.lfd = lfd, .drop_for_uaf = false};
    assert(xiaotai_signal_init(&broker.stop_sig) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.connected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.subscribed) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.data_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.published) == XIAOTAI_OK);

    pthread_t btid;
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);

    char uri[64];
    snprintf(uri, sizeof(uri), "mqtt://127.0.0.1:%u", (unsigned)port);
    xiaotai_mqtt_config_t cfg = {
        .uri = uri,
        .client_id = "xt_client_1",
        .rx_buffer_bytes = 16U, /* Force multi-fragment delivery of 40-byte payload! */
        .outbox_limit_bytes = 64U,
        .handler = mqtt_handler,
        .ctx = &obs,
    };
    const xiaotai_mqtt_create_options_t opts = {
        .struct_size = sizeof(opts),
        .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED,
    };
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts, &cli) == XIAOTAI_OK && cli != NULL);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));

    /* Subscribe and verify SUBACK dispatch + inbound fragmented PUBLISH + client PUBACK. */
    const xiaotai_mqtt_topic_t top = {.topic = "cmd/test", .qos = 1U};
    int32_t sub_mid = 0;
    assert(xiaotai_mqtt_subscribe(cli, &top, 1U, &sub_mid) == XIAOTAI_OK && sub_mid > 0);
    assert(xiaotai_signal_take(&obs.subscribed, 2000U));
    assert(obs.sub_mid == sub_mid && obs.sub_granted == 1U);

    assert(xiaotai_signal_take(&obs.data_done, 2000U));
    assert(obs.rx_frags >= 3); /* 40 bytes / 16-byte rx_buf => 3 fragments */
    assert(strcmp(obs.rx_topic, "cmd/test") == 0);
    assert(obs.rx_total == 40U &&
           memcmp(obs.rx_data, "0123456789abcdefghijklmnopqrstuvwxyzABCD", 40U) == 0);

    /* Outbox limit enforcement for SEND_QUEUED: oversize packet -> XIAOTAI_ERR_NO_MEM. */
    uint8_t big[80] = {0};
    int32_t dummy_mid = 99;
    assert(xiaotai_mqtt_publish(cli, "t/big", big, sizeof(big), 1U,
                                XIAOTAI_MQTT_SEND_QUEUED, &dummy_mid) == XIAOTAI_ERR_NO_MEM);
    assert(dummy_mid == 0);

    /* Normal SEND_QUEUED -> enqueued asynchronously, drained by owner task, PUBACK dispatched! */
    int32_t pub_mid = 0;
    assert(xiaotai_mqtt_publish(cli, "t/q", "hello", 5U, 1U,
                                XIAOTAI_MQTT_SEND_QUEUED, &pub_mid) == XIAOTAI_OK && pub_mid > 0);
    assert(xiaotai_signal_take(&obs.published, 2000U));
    assert(obs.pub_mid == pub_mid);
    assert(atomic_load(&broker.saw_puback));
    assert(atomic_load(&broker.pub_received) >= 1);

    xiaotai_mqtt_stats_t mst = {0};
    xiaotai_mqtt_stats(cli, &mst);
    assert(mst.messages == 1U && mst.fragments >= 3U && mst.outbox_full == 1U && mst.published >= 1U);

    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    /* 3. Concurrent TLS SEND_NOW + sudden disconnect + stop() UAF stress test! */
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);
    snprintf(uri, sizeof(uri), "mqtts://127.0.0.1:%u", (unsigned)port);
    cfg.uri = uri;
    cfg.rx_buffer_bytes = 256U;
    cfg.outbox_limit_bytes = 512U;
    broker.drop_for_uaf = true;
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);

    assert(xiaotai_mqtt_create_with_options(&cfg, &opts, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));

    writer_arg_t warg = {.cli = cli};
    atomic_store(&warg.stop, false);
    pthread_t wtid;
    assert(pthread_create(&wtid, NULL, mqtt_writer_thread, &warg) == 0);
    xiaotai_delay_ms(50U); /* overlaps broker disconnect at 30ms */
    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    atomic_store(&warg.stop, true);
    pthread_join(wtid, NULL);
    pthread_join(btid, NULL);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);

    assert(atomic_load(&s_tls.uaf_faults) == 0);
    assert(atomic_load(&s_tls.concurrent_ssl_faults) == 0);

    xiaotai_signal_deinit(&obs.published);
    xiaotai_signal_deinit(&obs.data_done);
    xiaotai_signal_deinit(&obs.subscribed);
    xiaotai_signal_deinit(&obs.connected);
    xiaotai_signal_deinit(&broker.stop_sig);
    close(lfd);
}

/* --------------------------------------------------------------- Clock test */

static void test_clock_service(void)
{
    s_tls.rtc_unix_ms = 0;
    const char *servers[] = {"127.0.0.1"};
    const xiaotai_clock_config_t ccfg = {
        .servers = servers,
        .server_count = 1U,
        .timezone = "UTC0",
        .probe = false,
        .keep_running = false,
    };
    assert(xiaotai_clock_init(&ccfg) == XIAOTAI_OK);
    /* Start sync with probe=false: background clock_service_start() MUST start
     * cleanly (NOT fail immediately with starts==0!). */
    const xiaotai_err_t err = xiaotai_clock_sync(40U);
    assert(err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_FAIL);
    xiaotai_clock_stats_t cst = {0};
    xiaotai_clock_stats(&cst);
    assert(cst.starts >= 1U);

    /* Manual wall-clock set marks synced cleanly. */
    const int64_t t_2026 = 1767225600000LL;
    assert(xiaotai_clock_set_unix_ms(t_2026) == XIAOTAI_OK);
    assert(xiaotai_clock_synced());
    assert(xiaotai_clock_unix_ms() == t_2026);
    clock_bk_test_shutdown();
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_http();
    test_mqtt();
    test_clock_service();
    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    puts("port_beken_net: ok");
    return 0;
}
