// SPDX-License-Identifier: MIT
/* Host unit tests for BK7258 compiled-in default Root CA bundle
 * (port/beken/bk_default_ca_pem.h + port/beken/tls_ca.c + port/beken/chip_bk.c):
 *   - Verifies XIAOTAI_CHIP_NETWORK advertises XIAOTAI_CHIP_NETWORK_TLS when
 *     compiled with default settings (no XIAOTAI_BK_DISABLE_DEFAULT_CA).
 *   - Verifies xiaotai_bk_tls_has_ca() == true out-of-the-box with zero
 *     runtime heap/SRAM allocation (bk_tls_ca_acquire() returns ref == NULL).
 *   - Verifies PEM NUL termination, framing, multiple certificate blocks, and
 *     absence of any PRIVATE KEY blocks.
 *   - Verifies out-of-the-box https:// and mqtts:// handshakes pass the
 *     compiled-in default Root CA PEM to mbedtls_x509_crt_parse().
 *   - Verifies runtime override via xiaotai_bk_tls_set_ca_pem() and clean
 *     fallback to the static default CA when cleared (0 memory leaks). */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "bk_internal.h"
#include "bus_bk.h"
#include "bus_internal.h"
#include "wifi_bk.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"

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
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>

/* Minimal bus/stream op stubs required to link chip_bk.c in this focused test. */
const xiaotai_i2c_ops_t bus_i2c = {0};
const xiaotai_spi_ops_t bus_spi = {0};
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_pwm_config_ops_t bus_pwm = {0};
const xiaotai_stream_ops_t bk_pcm_ops = {0};
const xiaotai_stream_ops_t bk_display_ops = {0};
const xiaotai_stream_ops_t bk_camera_ops = {0};
const xiaotai_stream_ops_t bk_codec_ops = {0};

/* ------------------------------------------- mock lwip_fcntl + mbedTLS */

int bk_mock_socket(int domain, int type, int protocol)
{
    return socket(domain, type, protocol);
}

int bk_mock_close(int fd)
{
    return close(fd);
}

int bk_mock_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    va_start(ap, cmd);
    int arg = 0;
    if (cmd == F_SETFL) arg = va_arg(ap, int);
    va_end(ap);

    if (cmd == F_GETFL) return 0;
    if (cmd == F_SETFL) {
        if ((arg & ~1) != 0) {
            errno = ENOSYS;
            return -1;
        }
        int nb = (arg & 1) ? 1 : 0;
        return ioctl(fd, FIONBIO, &nb);
    }
    errno = ENOSYS;
    return -1;
}

static struct {
    atomic_int parse_calls;
    const unsigned char *last_buf;
    size_t last_len;
    size_t last_cert_count;
} s_crt;

static size_t validate_pem_bundle(const char *pem, size_t len)
{
    assert(pem != NULL);
    assert(len > 1U);
    assert(pem[len - 1U] == '\0');
    assert(strlen(pem) + 1U == len);
    assert(strstr(pem, "PRIVATE KEY") == NULL);

    static const char kBegin[] = "-----BEGIN CERTIFICATE-----\n";
    static const char kEnd[] = "\n-----END CERTIFICATE-----\n";
    size_t count = 0U;
    const char *p = pem;
    while (*p != '\0') {
        const char *b = strstr(p, kBegin);
        if (!b) break;
        const char *body = b + sizeof(kBegin) - 1U;
        const char *e = strstr(body, kEnd);
        assert(e != NULL && e > body);
        /* Every character inside the base64 body must be valid base64 or LF. */
        for (const char *c = body; c < e; ++c) {
            const unsigned char u = (unsigned char)*c;
            const bool ok = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                            (u >= '0' && u <= '9') || u == '+' || u == '/' ||
                            u == '=' || u == '\n';
            assert(ok);
        }
        ++count;
        p = e + sizeof(kEnd) - 1U;
    }
    return count;
}

void mbedtls_x509_crt_init(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); crt->initialized = 1; }
void mbedtls_x509_crt_free(mbedtls_x509_crt *crt) { memset(crt, 0, sizeof(*crt)); }
int mbedtls_x509_crt_parse(mbedtls_x509_crt *chain, const unsigned char *buf, size_t buflen)
{
    if (!buf || buflen <= 1U || buf[buflen - 1U] != '\0') return -1;
    const size_t certs = validate_pem_bundle((const char *)buf, buflen);
    if (certs == 0U) return -1;
    s_crt.last_buf = buf;
    s_crt.last_len = buflen;
    s_crt.last_cert_count = certs;
    atomic_fetch_add(&s_crt.parse_calls, 1);
    chain->parsed_ok = 1;
    chain->last_len = buflen;
    return 0;
}

void mbedtls_entropy_init(mbedtls_entropy_context *ctx) { ctx->initialized = 1; }
void mbedtls_entropy_free(mbedtls_entropy_context *ctx) { ctx->initialized = 0; }
int mbedtls_entropy_func(void *data, unsigned char *output, size_t len)
{
    (void)data;
    memset(output, 0x33, len);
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
    memset(output, 0x77, output_len);
    return 0;
}

void mbedtls_ssl_init(mbedtls_ssl_context *ssl) { memset(ssl, 0, sizeof(*ssl)); ssl->initialized = 1; }
void mbedtls_ssl_free(mbedtls_ssl_context *ssl) { memset(ssl, 0, sizeof(*ssl)); }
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
}
void mbedtls_ssl_conf_authmode(mbedtls_ssl_config *conf, int authmode) { conf->authmode = authmode; }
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
    if (!ssl->conf || !ssl->conf->ca_chain || !ssl->conf->ca_chain->parsed_ok ||
        ssl->conf->authmode != MBEDTLS_SSL_VERIFY_REQUIRED) {
        return -0x2700;
    }
    return 0;
}
int mbedtls_ssl_read(mbedtls_ssl_context *ssl, unsigned char *buf, size_t len)
{
    return ssl->f_recv(ssl->bio_ctx, buf, len);
}
int mbedtls_ssl_write(mbedtls_ssl_context *ssl, const unsigned char *buf, size_t len)
{
    return ssl->f_send(ssl->bio_ctx, buf, len);
}
size_t mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context *ssl) { (void)ssl; return 0U; }
int mbedtls_ssl_check_pending(const mbedtls_ssl_context *ssl) { (void)ssl; return 0; }
int mbedtls_ssl_close_notify(mbedtls_ssl_context *ssl) { (void)ssl; return 0; }

/* ------------------------------------------- loopback helpers */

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
    assert(listen(lfd, 4) == 0);
    *out_port = ntohs(addr.sin_port);
    return lfd;
}

static void *https_server_once(void *arg)
{
    int lfd = *(int *)arg;
    int cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    char req[512];
    (void)recv(cfd, req, sizeof(req), 0);
    const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
    (void)send(cfd, resp, strlen(resp), 0);
    close(cfd);
    return NULL;
}

static void *mqtts_broker_once(void *arg)
{
    int lfd = *(int *)arg;
    int cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    uint8_t buf[256];
    if (recv(cfd, buf, sizeof(buf), 0) > 0) {
        const uint8_t connack[4] = {0x20U, 0x02U, 0x00U, 0x00U};
        (void)send(cfd, connack, sizeof(connack), 0);
        while (recv(cfd, buf, 1U, 0) > 0) {}
    }
    close(cfd);
    return NULL;
}

static void on_mqtt_event(void *ctx, const xiaotai_mqtt_event_t *ev)
{
    xiaotai_signal_t *connected = (xiaotai_signal_t *)ctx;
    if (ev->kind == XIAOTAI_MQTT_CONNECTED) xiaotai_signal_give(connected);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);

    /* 1. Chip capability discovery advertises WIFI | TLS out-of-the-box. */
    const xiaotai_chip_cap_t *net = xiaotai_chip_query(XIAOTAI_CHIP_NETWORK);
    assert(net != NULL);
    assert((net->features & XIAOTAI_CHIP_NETWORK_WIFI) != 0U);
    assert((net->features & XIAOTAI_CHIP_NETWORK_TLS) != 0U);

    /* 2. Default Root CA is available without any runtime allocation (ref == NULL). */
    assert(xiaotai_bk_tls_has_ca());
    const char *default_pem = NULL;
    size_t default_len = 0U;
    bk_tls_ca_t *ref = bk_tls_ca_acquire(&default_pem, &default_len);
    assert(ref == NULL);
    assert(default_pem != NULL && default_len > 1000U);
    const size_t cert_count = validate_pem_bundle(default_pem, default_len);
    assert(cert_count >= 4U);
    bk_tls_ca_release(ref);

    /* 3. Out-of-the-box https:// request uses the static default Root CA PEM. */
    uint16_t port = 0U;
    int lfd = make_listener(&port);
    pthread_t tid;
    assert(pthread_create(&tid, NULL, https_server_once, &lfd) == 0);

    xiaotai_http_t *http = NULL;
    assert(xiaotai_http_create(NULL, &http) == XIAOTAI_OK && http != NULL);
    char url[64];
    snprintf(url, sizeof(url), "https://127.0.0.1:%u/ping", (unsigned)port);
    uint8_t body[16] = {0};
    const xiaotai_http_request_t req = {
        .method = XIAOTAI_HTTP_GET,
        .url = url,
        .timeout_ms = 2000U,
    };
    xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(http, &req, &resp) == XIAOTAI_OK);
    assert(resp.status == 200 && resp.size == 2U && memcmp(body, "ok", 2U) == 0);
    assert(atomic_load(&s_crt.parse_calls) == 1);
    assert(s_crt.last_buf == (const unsigned char *)default_pem);
    assert(s_crt.last_len == default_len);
    assert(s_crt.last_cert_count == cert_count);
    pthread_join(tid, NULL);
    xiaotai_http_destroy(http);

    /* 4. Out-of-the-box mqtts:// client uses the static default Root CA PEM. */
    assert(pthread_create(&tid, NULL, mqtts_broker_once, &lfd) == 0);
    xiaotai_signal_t connected;
    assert(xiaotai_signal_init(&connected) == XIAOTAI_OK);
    char uri[64];
    snprintf(uri, sizeof(uri), "mqtts://127.0.0.1:%u", (unsigned)port);
    const xiaotai_mqtt_config_t mcfg = {
        .uri = uri,
        .client_id = "xt_bk_default_ca",
        .handler = on_mqtt_event,
        .ctx = &connected,
    };
    const xiaotai_mqtt_create_options_t mopts = {
        .struct_size = sizeof(mopts),
        .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED,
    };
    xiaotai_mqtt_t *mqtt = NULL;
    assert(xiaotai_mqtt_create_with_options(&mcfg, &mopts, &mqtt) == XIAOTAI_OK && mqtt != NULL);
    assert(xiaotai_mqtt_start(mqtt) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&connected, 2000U));
    assert(atomic_load(&s_crt.parse_calls) == 2);
    assert(s_crt.last_buf == (const unsigned char *)default_pem);
    assert(s_crt.last_len == default_len);
    assert(xiaotai_mqtt_stop(mqtt) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(mqtt) == XIAOTAI_OK);
    pthread_join(tid, NULL);
    xiaotai_signal_deinit(&connected);
    close(lfd);

    /* 5. Runtime override replaces active CA; clearing restores static default CA with 0 leaks. */
    static const char kCustomCa[] =
        "-----BEGIN CERTIFICATE-----\nQUJDREVGR0hJSktMTU5PUA==\n-----END CERTIFICATE-----\n";
    assert(xiaotai_bk_tls_set_ca_pem(kCustomCa, sizeof(kCustomCa)) == XIAOTAI_OK);
    assert(xiaotai_bk_tls_has_ca());
    const char *ov_pem = NULL;
    size_t ov_len = 0U;
    bk_tls_ca_t *ov_ref = bk_tls_ca_acquire(&ov_pem, &ov_len);
    assert(ov_ref != NULL);
    assert(ov_pem != default_pem && ov_len == sizeof(kCustomCa));
    assert(strcmp(ov_pem, kCustomCa) == 0);
    bk_tls_ca_release(ov_ref);

    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    assert(xiaotai_bk_tls_has_ca());
    const char *restored_pem = NULL;
    size_t restored_len = 0U;
    bk_tls_ca_t *restored_ref = bk_tls_ca_acquire(&restored_pem, &restored_len);
    assert(restored_ref == NULL);
    assert(restored_pem == default_pem && restored_len == default_len);
    bk_tls_ca_release(restored_ref);

    puts("port_beken_default_ca: ok");
    return 0;
}
