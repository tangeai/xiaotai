// SPDX-License-Identifier: MIT
/* xiaotai/port/http.h on Beken BK7258 (lwIP TCP sockets + mbedTLS 3.5.2),
 * reusing port/common/http_rules.c for URL/header/body/timeout policy.
 *
 * Implements:
 *   - TLS CA chain verification (MBEDTLS_SSL_VERIFY_REQUIRED via bk_tls_ca_pem;
 *     returns XIAOTAI_ERR_NOT_SUPPORTED for https:// when no CA store is configured).
 *   - Strict monotonic deadline & per-I/O budget enforcement across nonblocking
 *     connect, TLS handshake, send, and receive, with responsive cancellation.
 *   - Strict Content-Length and streaming Transfer-Encoding: chunked parsing. */
#include "xiaotai/port/http.h"
#include "bk_internal.h"
#include "bk_sock_err.h"
#include "http_rules.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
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

#define BK_HTTP_DEFAULT_RX 1024U
#define BK_HTTP_DEFAULT_TX 512U
#define BK_HTTP_POLL_SLICE_MS 25U

struct xiaotai_http {
    xiaotai_http_options_t opts;
    int fd;
    bool tls_active;
    bool connected;
    uint32_t bio_spurious_rx;
    uint32_t bio_spurious_tx;
    int32_t last_sock_err;
    http_origin_t origin;
    /* Exclusive from http_try_acquire through http_release. Head, upload
     * and receive run sequentially and share one PSRAM buffer. */
    http_origin_t req_origin;
    uint8_t io_buf[1024];
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cacert;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_entropy_context entropy;
    /* Guarded by s_state_guard rather than C11 exclusive atomics so
     * xiaotai_http_t can safely reside in PSRAM (XIAOTAI_MEM_BULK) on BK7258. */
    bool busy;
    bool cancel;
};

_Static_assert(HTTP_CHUNK_MAX <= sizeof(((xiaotai_http_t *)0)->io_buf), "HTTP upload must fit");

enum {
    HTTP_GUARD_EMPTY = 0U,
    HTTP_GUARD_INIT = 1U,
    HTTP_GUARD_READY = 2U,
};

static atomic_uint s_state_guard_state XIAOTAI_BK_SPINLOCK_ATTR;
static xiaotai_critical_t s_state_guard;
static xiaotai_http_stats_t s_stats;

static bool ensure_state_guard(void)
{
    unsigned state = atomic_load_explicit(&s_state_guard_state, memory_order_acquire);
    if (state == HTTP_GUARD_READY) return true;

    unsigned expected = HTTP_GUARD_EMPTY;
    if (atomic_compare_exchange_strong_explicit(&s_state_guard_state, &expected, HTTP_GUARD_INIT,
                                                memory_order_acq_rel, memory_order_acquire)) {
        xiaotai_critical_init(&s_state_guard);
        atomic_store_explicit(&s_state_guard_state, HTTP_GUARD_READY, memory_order_release);
        return true;
    }
    for (unsigned spin = 0U; spin < 100U; ++spin) {
        state = atomic_load_explicit(&s_state_guard_state, memory_order_acquire);
        if (state == HTTP_GUARD_READY) return true;
        if (state == HTTP_GUARD_EMPTY) return false;
        xiaotai_delay_ms(1U);
    }
    return false;
}

static bool http_is_cancelled(const xiaotai_http_t *c)
{
    xiaotai_critical_enter(&s_state_guard);
    const bool cancelled = c->cancel;
    xiaotai_critical_exit(&s_state_guard);
    return cancelled;
}

static bool http_try_acquire(xiaotai_http_t *c)
{
    xiaotai_critical_enter(&s_state_guard);
    const bool was_busy = c->busy;
    if (!was_busy) {
        c->busy = true;
        c->cancel = false;
    }
    xiaotai_critical_exit(&s_state_guard);
    return !was_busy;
}

static void http_release(xiaotai_http_t *c)
{
    memset(c->io_buf, 0, sizeof(c->io_buf));
    memset(&c->req_origin, 0, sizeof(c->req_origin));
    xiaotai_critical_enter(&s_state_guard);
    c->busy = false;
    xiaotai_critical_exit(&s_state_guard);
}

static uint32_t elapsed_ms(int64_t start_us)
{
    const int64_t dt = xiaotai_time_us() - start_us;
    return dt > 0 ? (uint32_t)(dt / 1000) : 0U;
}

static bool ascii_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

static bool header_has_chunked(const char *val)
{
    const char *p = val;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') ++p;
        const char *start = p;
        while (*p && *p != ',' && *p != ' ' && *p != '\t') ++p;
        const size_t len = (size_t)(p - start);
        if (len == 7U &&
            tolower((unsigned char)start[0]) == 'c' &&
            tolower((unsigned char)start[1]) == 'h' &&
            tolower((unsigned char)start[2]) == 'u' &&
            tolower((unsigned char)start[3]) == 'n' &&
            tolower((unsigned char)start[4]) == 'k' &&
            tolower((unsigned char)start[5]) == 'e' &&
            tolower((unsigned char)start[6]) == 'd') {
            return true;
        }
        while (*p && *p != ',') ++p;
    }
    return false;
}

static bool parse_content_length(const char *val, int64_t *out)
{
    while (*val == ' ' || *val == '\t') ++val;
    if (*val < '0' || *val > '9') return false;
    uint64_t acc = 0U;
    while (*val >= '0' && *val <= '9') {
        const uint64_t d = (uint64_t)(*val - '0');
        if (acc > ((uint64_t)INT64_MAX - d) / 10ULL) return false;
        acc = acc * 10ULL + d;
        ++val;
    }
    while (*val == ' ' || *val == '\t') ++val;
    if (*val != '\0') return false;
    *out = (int64_t)acc;
    return true;
}

static void drop_connection(xiaotai_http_t *c)
{
    if (c->tls_active) {
        (void)mbedtls_ssl_close_notify(&c->ssl);
        mbedtls_ssl_free(&c->ssl);
        mbedtls_ssl_config_free(&c->conf);
        mbedtls_x509_crt_free(&c->cacert);
        mbedtls_ctr_drbg_free(&c->drbg);
        mbedtls_entropy_free(&c->entropy);
        c->tls_active = false;
    }
    if (c->fd >= 0) {
        lwip_close(c->fd);
        c->fd = -1;
    }
    c->connected = false;
    c->bio_spurious_rx = 0U;
    c->bio_spurious_tx = 0U;
    c->last_sock_err = 0;
}

static int tls_bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    xiaotai_http_t *c = (xiaotai_http_t *)ctx;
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

static int tls_bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    xiaotai_http_t *c = (xiaotai_http_t *)ctx;
    const ssize_t n = lwip_recv(c->fd, buf, len, 0);
    const int err = errno;
    if (n > 0) {
        c->bio_spurious_rx = 0U;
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

/* Wait for socket readability/writability up to op_budget_ms while honoring
 * request cancellation, total request deadline, and bounded retry backoff. */
static xiaotai_err_t wait_socket_io(xiaotai_http_t *c, bool for_write, uint32_t spurious_cnt,
                                    const xiaotai_http_request_t *request,
                                    int64_t req_start_us, int64_t op_start_us)
{
    uint32_t backoff_ms = bk_sock_retry_backoff_ms(spurious_cnt);
    for (;;) {
        if (http_is_cancelled(c)) {
            return XIAOTAI_ERR_INVALID_STATE;
        }
        const uint32_t total_left = http_rules_io_budget(request, elapsed_ms(req_start_us));
        if (total_left == 0U) return XIAOTAI_ERR_TIMEOUT;

        uint32_t op_left = total_left;
        if (request->io_timeout_ms > 0U) {
            const uint32_t op_el = elapsed_ms(op_start_us);
            if (op_el >= request->io_timeout_ms) return XIAOTAI_ERR_TIMEOUT;
            const uint32_t rem = request->io_timeout_ms - op_el;
            if (rem < op_left) op_left = rem;
        }

        if (backoff_ms > 0U) {
            const uint32_t nap = backoff_ms < op_left ? backoff_ms : op_left;
            xiaotai_delay_ms(nap);
            backoff_ms = 0U;
            continue;
        }

        const uint32_t slice = op_left < BK_HTTP_POLL_SLICE_MS ? op_left : BK_HTTP_POLL_SLICE_MS;
        int wait_err = 0;
        const int r = bk_sock_wait_ready(c->fd, for_write, slice, &wait_err);
        if (r > 0) return XIAOTAI_OK;
        if (r < 0) {
            if (wait_err != 0) c->last_sock_err = wait_err;
            return XIAOTAI_FAIL;
        }
    }
}

static void http_backfill_wait_error(xiaotai_http_t *c, xiaotai_err_t werr, int32_t *plat_err)
{
    if (werr != XIAOTAI_FAIL || !plat_err) return;
    *plat_err = c->last_sock_err;
}

static xiaotai_err_t transport_send_all(xiaotai_http_t *c, const uint8_t *data, size_t len,
                                        const xiaotai_http_request_t *request, int64_t req_start_us,
                                        int32_t *plat_err)
{
    size_t sent = 0U;
    uint32_t spurious_tx = 0U;
    c->bio_spurious_tx = 0U;
    c->last_sock_err = 0;
    while (sent < len) {
        if (http_is_cancelled(c)) return XIAOTAI_ERR_INVALID_STATE;
        if (http_rules_io_budget(request, elapsed_ms(req_start_us)) == 0U) {
            return XIAOTAI_ERR_TIMEOUT;
        }
        const int64_t op_start = xiaotai_time_us();
        for (;;) {
            if (http_is_cancelled(c)) {
                return XIAOTAI_ERR_INVALID_STATE;
            }
            int n;
            if (c->tls_active) {
                n = mbedtls_ssl_write(&c->ssl, data + sent, len - sent);
                if (n == MBEDTLS_ERR_SSL_WANT_WRITE || n == MBEDTLS_ERR_SSL_WANT_READ) {
                    const bool want_write = (n == MBEDTLS_ERR_SSL_WANT_WRITE);
                    const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                    const xiaotai_err_t werr =
                        wait_socket_io(c, want_write, cnt, request, req_start_us, op_start);
                    if (werr != XIAOTAI_OK) {
                        http_backfill_wait_error(c, werr, plat_err);
                        return werr;
                    }
                    continue;
                }
                if (n <= 0) {
                    if (plat_err) *plat_err = c->last_sock_err ? c->last_sock_err : n;
                    return XIAOTAI_FAIL;
                }
            } else {
                n = (int)lwip_send(c->fd, data + sent, len - sent, 0);
                const int err = errno;
                if (n < 0) {
                    int resolved = err;
                    if (bk_sock_send_is_would_block(c->fd, err, &spurious_tx, &resolved)) {
                        const xiaotai_err_t werr =
                            wait_socket_io(c, true, spurious_tx, request, req_start_us, op_start);
                        if (werr != XIAOTAI_OK) {
                            http_backfill_wait_error(c, werr, plat_err);
                            return werr;
                        }
                        continue;
                    }
                    if (plat_err) *plat_err = resolved;
                    return XIAOTAI_FAIL;
                }
                if (n == 0) {
                    if (plat_err) *plat_err = ECONNRESET;
                    return XIAOTAI_FAIL;
                }
                spurious_tx = 0U;
            }
            sent += (size_t)n;
            break;
        }
    }
    return XIAOTAI_OK;
}

/* Returns XIAOTAI_OK with *got >= 0 (0 == EOF), or TIMEOUT / INVALID_STATE / FAIL. */
static xiaotai_err_t transport_recv_some(xiaotai_http_t *c, uint8_t *buf, size_t cap,
                                         const xiaotai_http_request_t *request, int64_t req_start_us,
                                         size_t *got, int32_t *plat_err)
{
    *got = 0U;
    uint32_t spurious_rx = 0U;
    c->bio_spurious_rx = 0U;
    c->last_sock_err = 0;
    const int64_t op_start = xiaotai_time_us();
    for (;;) {
        if (http_is_cancelled(c)) {
            return XIAOTAI_ERR_INVALID_STATE;
        }
        /* Enforce total request deadline BEFORE reading, so a continuously
         * readable trickle stream cannot bypass timeout_ms. */
        if (http_rules_io_budget(request, elapsed_ms(req_start_us)) == 0U) {
            return XIAOTAI_ERR_TIMEOUT;
        }
        int n;
        if (c->tls_active) {
            n = mbedtls_ssl_read(&c->ssl, buf, cap);
            if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return XIAOTAI_OK;
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                const bool want_write = (n == MBEDTLS_ERR_SSL_WANT_WRITE);
                const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                const xiaotai_err_t werr =
                    wait_socket_io(c, want_write, cnt, request, req_start_us, op_start);
                if (werr != XIAOTAI_OK) {
                    http_backfill_wait_error(c, werr, plat_err);
                    return werr;
                }
                continue;
            }
            if (n < 0) {
                if (plat_err) *plat_err = c->last_sock_err ? c->last_sock_err : n;
                return XIAOTAI_FAIL;
            }
        } else {
            n = (int)lwip_recv(c->fd, buf, cap, 0);
            const int err = errno;
            if (n == 0) {
                /* Peer closed TCP connection (FIN EOF): never treat as EAGAIN. */
                *got = 0U;
                return XIAOTAI_OK;
            }
            if (n < 0) {
                int resolved = err;
                if (bk_sock_recv_is_would_block(c->fd, err, &spurious_rx, &resolved)) {
                    const xiaotai_err_t werr =
                        wait_socket_io(c, false, spurious_rx, request, req_start_us, op_start);
                    if (werr != XIAOTAI_OK) {
                        http_backfill_wait_error(c, werr, plat_err);
                        return werr;
                    }
                    continue;
                }
                if (plat_err) *plat_err = resolved;
                return XIAOTAI_FAIL;
            }
            spurious_rx = 0U;
        }
        *got = (size_t)n;
        return XIAOTAI_OK;
    }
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

/* Streaming HTTP/1.1 Transfer-Encoding: chunked decoder. */
typedef enum {
    CHUNK_SIZE_HEX = 0,
    CHUNK_SIZE_EXT,
    CHUNK_SIZE_LF,
    CHUNK_DATA,
    CHUNK_DATA_CR,
    CHUNK_DATA_LF,
    CHUNK_TRAILER_START,
    CHUNK_TRAILER_LINE,
    CHUNK_TRAILER_LF,
    CHUNK_DONE,
} chunk_state_t;

typedef struct {
    chunk_state_t state;
    uint64_t remaining;
    bool saw_digit;
} chunk_decoder_t;

static xiaotai_err_t chunk_feed(chunk_decoder_t *dec, xiaotai_http_response_t *resp,
                                const uint8_t *buf, size_t len)
{
    size_t i = 0U;
    while (i < len && dec->state != CHUNK_DONE) {
        const uint8_t ch = buf[i];
        switch (dec->state) {
        case CHUNK_SIZE_HEX:
            if (ch >= '0' && ch <= '9') {
                if (dec->remaining > (UINT64_MAX >> 4)) return XIAOTAI_FAIL;
                dec->remaining = (dec->remaining << 4) | (uint64_t)(ch - '0');
                dec->saw_digit = true;
                ++i;
            } else if (ch >= 'a' && ch <= 'f') {
                if (dec->remaining > (UINT64_MAX >> 4)) return XIAOTAI_FAIL;
                dec->remaining = (dec->remaining << 4) | (uint64_t)(ch - 'a' + 10);
                dec->saw_digit = true;
                ++i;
            } else if (ch >= 'A' && ch <= 'F') {
                if (dec->remaining > (UINT64_MAX >> 4)) return XIAOTAI_FAIL;
                dec->remaining = (dec->remaining << 4) | (uint64_t)(ch - 'A' + 10);
                dec->saw_digit = true;
                ++i;
            } else if (dec->saw_digit && (ch == ';' || ch == ' ' || ch == '\t')) {
                dec->state = CHUNK_SIZE_EXT;
                ++i;
            } else if (dec->saw_digit && ch == '\r') {
                dec->state = CHUNK_SIZE_LF;
                ++i;
            } else {
                return XIAOTAI_FAIL;
            }
            break;
        case CHUNK_SIZE_EXT:
            if (ch == '\r') dec->state = CHUNK_SIZE_LF;
            ++i;
            break;
        case CHUNK_SIZE_LF:
            if (ch != '\n') return XIAOTAI_FAIL;
            ++i;
            dec->saw_digit = false;
            dec->state = dec->remaining == 0U ? CHUNK_TRAILER_START : CHUNK_DATA;
            break;
        case CHUNK_DATA: {
            const size_t avail = len - i;
            const size_t take = (uint64_t)avail < dec->remaining ? avail : (size_t)dec->remaining;
            const xiaotai_err_t err = http_rules_consume(resp, buf + i, take);
            if (err != XIAOTAI_OK) return err;
            i += take;
            dec->remaining -= (uint64_t)take;
            if (dec->remaining == 0U) dec->state = CHUNK_DATA_CR;
            break;
        }
        case CHUNK_DATA_CR:
            if (ch != '\r') return XIAOTAI_FAIL;
            dec->state = CHUNK_DATA_LF;
            ++i;
            break;
        case CHUNK_DATA_LF:
            if (ch != '\n') return XIAOTAI_FAIL;
            dec->remaining = 0U;
            dec->saw_digit = false;
            dec->state = CHUNK_SIZE_HEX;
            ++i;
            break;
        case CHUNK_TRAILER_START:
            if (ch == '\r') {
                dec->state = CHUNK_TRAILER_LF;
            } else {
                dec->state = CHUNK_TRAILER_LINE;
            }
            ++i;
            break;
        case CHUNK_TRAILER_LINE:
            if (ch == '\n') dec->state = CHUNK_TRAILER_START;
            ++i;
            break;
        case CHUNK_TRAILER_LF:
            if (ch != '\n') return XIAOTAI_FAIL;
            dec->state = CHUNK_DONE;
            ++i;
            break;
        case CHUNK_DONE:
            break;
        }
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_http_create(const xiaotai_http_options_t *options, xiaotai_http_t **client)
{
    if (!client) return XIAOTAI_ERR_INVALID_ARG;
    *client = NULL;
    if (!ensure_state_guard()) return XIAOTAI_ERR_BUSY;
    xiaotai_http_t *c = (xiaotai_http_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, sizeof(*c));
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
    if (!client || !client->connected || !bk_sock_fd_valid(client->fd)) {
        if (client && client->connected) drop_connection(client);
        return false;
    }
    if (client->tls_active &&
        (mbedtls_ssl_get_bytes_avail(&client->ssl) > 0U ||
         mbedtls_ssl_check_pending(&client->ssl) != 0)) {
        /* Unread decrypted or buffered TLS record/alert rules out safe reuse. */
        drop_connection(client);
        return false;
    }
    fd_set rfds;
    fd_set efds;
    FD_ZERO(&rfds);
    FD_ZERO(&efds);
    FD_SET(client->fd, &rfds);
    FD_SET(client->fd, &efds);
    struct timeval zero_tv = {.tv_sec = 0, .tv_usec = 0};
    const int sr = lwip_select(client->fd + 1, &rfds, NULL, &efds, &zero_tv);
    if (sr == 0) return true;
    if (sr < 0 || FD_ISSET(client->fd, &efds)) {
        const int pending = bk_sock_pending_error(client->fd);
        if (pending) bk_sock_failure("idle", client->fd, sr, pending, "fd", NULL);
        drop_connection(client);
        return false;
    }
    /* Socket is readable: peer closed (FIN/RST) or sent unexpected data. */
    uint8_t probe = 0U;
    const ssize_t r = lwip_recv(client->fd, &probe, 1U, MSG_PEEK | MSG_DONTWAIT);
    const int err = errno;
    if (r < 0 && bk_sock_recv_is_would_block(client->fd, err, NULL, NULL)) {
        return true;
    }
    drop_connection(client);
    return false;
}

void xiaotai_http_close(xiaotai_http_t *client)
{
    if (client) drop_connection(client);
}

void xiaotai_http_cancel(xiaotai_http_t *client)
{
    if (!client) return;
    xiaotai_critical_enter(&s_state_guard);
    client->cancel = true;
    xiaotai_critical_exit(&s_state_guard);
}

void xiaotai_http_stats(xiaotai_http_stats_t *stats)
{
    if (stats) *stats = s_stats;
}

/* Keep DNS and TLS setup locals out of the reusable connection path. */
static __attribute__((noinline)) xiaotai_err_t open_connection(
    xiaotai_http_t *c, const http_origin_t *origin, const xiaotai_http_request_t *request,
    int64_t req_start_us, xiaotai_http_response_t *resp)
{
    const char *ca_pem = NULL;
    size_t ca_len = 0U;
    bk_tls_ca_t *ca_ref = origin->tls ? bk_tls_ca_acquire(&ca_pem, &ca_len) : NULL;
    if (origin->tls && (!ca_pem || ca_len == 0U)) {
        bk_tls_ca_release(ca_ref);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const int64_t t_res = xiaotai_time_us();
    resp->stage = XIAOTAI_HTTP_STAGE_RESOLVE;
    char port_str[8];
    (void)snprintf(port_str, sizeof(port_str), "%u", (unsigned)origin->port);

    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    const int gai_err = lwip_getaddrinfo(origin->host, port_str, &hints, &res);
    if (gai_err != 0 || !res) {
        bk_tls_ca_release(ca_ref);
        resp->platform_error = gai_err != 0 ? gai_err : EAI_FAIL;
        return XIAOTAI_FAIL;
    }
    resp->timing.resolve_ms = elapsed_ms(t_res);

    const int64_t t_conn = xiaotai_time_us();
    resp->stage = XIAOTAI_HTTP_STAGE_CONNECT;
    c->fd = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0) {
        resp->platform_error = bk_sock_setup_error("socket", c->fd, errno);
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        return XIAOTAI_FAIL;
    }
    const int flags = lwip_fcntl(c->fd, F_GETFL, 0);
    if (flags < 0 || lwip_fcntl(c->fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        resp->platform_error = bk_sock_setup_error("fcntl", c->fd, errno);
        lwip_freeaddrinfo(res);
        bk_tls_ca_release(ca_ref);
        drop_connection(c);
        return XIAOTAI_FAIL;
    }

    if (c->opts.no_delay) {
        int one = 1;
        if (lwip_setsockopt(c->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
            resp->platform_error = bk_sock_setup_error("nodelay", c->fd, errno);
            lwip_freeaddrinfo(res);
            bk_tls_ca_release(ca_ref);
            drop_connection(c);
            return XIAOTAI_FAIL;
        }
    }

    const int64_t op_start = xiaotai_time_us();
    int crc = lwip_connect(c->fd, res->ai_addr, res->ai_addrlen);
    const int conn_err = (crc != 0) ? errno : 0;
    if (crc != 0) {
        int check_err = conn_err;
        if (bk_sock_connect_in_progress(c->fd, conn_err, &check_err)) {
            c->last_sock_err = 0;
            const xiaotai_err_t werr = wait_socket_io(c, true, 0U, request, req_start_us, op_start);
            if (werr != XIAOTAI_OK) {
                if (werr == XIAOTAI_FAIL) {
                    resp->platform_error = c->last_sock_err;
                }
                lwip_freeaddrinfo(res);
                bk_tls_ca_release(ca_ref);
                drop_connection(c);
                return werr;
            }
            int so_err = 0;
            if (bk_sock_connect_finished_ok(c->fd, &so_err)) {
                crc = 0;
            } else {
                resp->platform_error = so_err;
            }
        } else {
            resp->platform_error = check_err;
        }
    }
    lwip_freeaddrinfo(res);
    if (crc != 0) {
        bk_tls_ca_release(ca_ref);
        drop_connection(c);
        return XIAOTAI_FAIL;
    }

    if (origin->tls) {
        mbedtls_ssl_init(&c->ssl);
        mbedtls_ssl_config_init(&c->conf);
        mbedtls_x509_crt_init(&c->cacert);
        mbedtls_ctr_drbg_init(&c->drbg);
        mbedtls_entropy_init(&c->entropy);
        c->tls_active = true;

        int rc = mbedtls_ctr_drbg_seed(&c->drbg, mbedtls_entropy_func, &c->entropy,
                                       (const unsigned char *)"xt_http", 7U);
        if (rc == 0) {
            rc = mbedtls_x509_crt_parse(&c->cacert, (const unsigned char *)ca_pem, ca_len);
        }
        bk_tls_ca_release(ca_ref);
        ca_ref = NULL;

        if (rc == 0) {
            rc = mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                             MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        }
        if (rc == 0) {
            mbedtls_ssl_conf_ca_chain(&c->conf, &c->cacert, NULL);
            mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
            mbedtls_ssl_conf_rng(&c->conf, mbedtls_ctr_drbg_random, &c->drbg);
            rc = mbedtls_ssl_setup(&c->ssl, &c->conf);
        }
        if (rc == 0) rc = mbedtls_ssl_set_hostname(&c->ssl, origin->host);
        if (rc == 0) {
            mbedtls_ssl_set_bio(&c->ssl, c, tls_bio_send, tls_bio_recv, NULL);
            c->bio_spurious_rx = 0U;
            c->bio_spurious_tx = 0U;
            c->last_sock_err = 0;
            const int64_t hs_start = xiaotai_time_us();
            for (;;) {
                if (http_is_cancelled(c)) {
                    drop_connection(c);
                    return XIAOTAI_ERR_INVALID_STATE;
                }
                if (http_rules_io_budget(request, elapsed_ms(req_start_us)) == 0U) {
                    drop_connection(c);
                    return XIAOTAI_ERR_TIMEOUT;
                }
                rc = mbedtls_ssl_handshake(&c->ssl);
                if (rc == 0) break;
                if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
                    const bool want_write = (rc == MBEDTLS_ERR_SSL_WANT_WRITE);
                    const uint32_t cnt = want_write ? c->bio_spurious_tx : c->bio_spurious_rx;
                    const xiaotai_err_t werr =
                        wait_socket_io(c, want_write, cnt, request, req_start_us, hs_start);
                    if (werr != XIAOTAI_OK) {
                        http_backfill_wait_error(c, werr, &resp->platform_error);
                        drop_connection(c);
                        return werr;
                    }
                    continue;
                }
                break;
            }
        }
        if (rc != 0) {
            resp->platform_error = (rc == -1 && c->last_sock_err != 0) ? c->last_sock_err : rc;
            drop_connection(c);
            return XIAOTAI_FAIL;
        }
    } else {
        bk_tls_ca_release(ca_ref);
    }

    resp->timing.connect_ms = elapsed_ms(t_conn);
    c->origin = *origin;
    c->connected = true;
    ++s_stats.connections;
    return XIAOTAI_OK;
}

static xiaotai_err_t validate_request(const xiaotai_http_request_t *request,
                                       const xiaotai_http_response_t *response,
                                       http_origin_t *origin)
{
    xiaotai_err_t err = http_rules_validate(request, response, origin);
    if (err != XIAOTAI_OK) return err;
    if (origin->tls && !xiaotai_bk_tls_has_ca()) return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

/* Preserve validation error precedence on contention without borrowing the
 * active request's scratch space or growing the normal perform frame. */
static __attribute__((noinline)) xiaotai_err_t busy_request_error(
    const xiaotai_http_request_t *request, const xiaotai_http_response_t *response)
{
    http_origin_t scratch;
    xiaotai_err_t err = validate_request(request, response, &scratch);
    return err == XIAOTAI_OK ? XIAOTAI_ERR_INVALID_STATE : err;
}

xiaotai_err_t xiaotai_http_perform(xiaotai_http_t *client, const xiaotai_http_request_t *request,
                                   xiaotai_http_response_t *response)
{
    if (!client || !request || !response) return XIAOTAI_ERR_INVALID_ARG;
    http_rules_reset(response);

    if (!http_try_acquire(client)) return busy_request_error(request, response);

    http_origin_t *origin = &client->req_origin;
    xiaotai_err_t err = validate_request(request, response, origin);
    if (err != XIAOTAI_OK) {
        http_release(client);
        return err;
    }

    if (request->cancelled && request->cancelled(request->cancel_ctx)) {
        ++s_stats.cancelled;
        http_release(client);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    const int64_t t_total = xiaotai_time_us();
    ++s_stats.requests;

    if (client->connected && http_rules_same_origin(&client->origin, origin) &&
        xiaotai_http_idle_connection(client)) {
        response->reused = true;
        ++s_stats.reused;
    } else {
        drop_connection(client);
        err = open_connection(client, origin, request, t_total, response);
        if (err != XIAOTAI_OK) goto done;
    }

    /* Send HTTP/1.1 request head + optional body. */
    const int64_t t_send = xiaotai_time_us();
    response->stage = XIAOTAI_HTTP_STAGE_SEND;
    char *head = (char *)client->io_buf;
    const size_t capacity = sizeof(client->io_buf);
    const size_t body_len = request->source ? request->source_size : request->body_size;
    int off = snprintf(head, capacity, "%s %s HTTP/1.1\r\nHost: %s\r\nConnection: %s\r\n",
                       method_name(request->method), url_path(request->url), origin->host,
                       request->keep_alive ? "keep-alive" : "close");
    if (off < 0 || (size_t)off >= capacity) {
        err = XIAOTAI_ERR_INVALID_SIZE;
        goto done;
    }
    for (size_t i = 0U; i < request->header_count; ++i) {
        int added = snprintf(head + off, capacity - (size_t)off, "%s: %s\r\n",
                             request->headers[i].name, request->headers[i].value);
        if (added < 0 || (size_t)(off + added) >= capacity) {
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
        off += added;
    }
    if (body_len > 0U || request->method == XIAOTAI_HTTP_POST || request->method == XIAOTAI_HTTP_PUT) {
        int added = snprintf(head + off, capacity - (size_t)off, "Content-Length: %zu\r\n", body_len);
        if (added < 0 || (size_t)(off + added) >= capacity) {
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
        off += added;
    }
    if ((size_t)off + 2U >= capacity) {
        err = XIAOTAI_ERR_INVALID_SIZE;
        goto done;
    }
    head[off++] = '\r';
    head[off++] = '\n';

    err = transport_send_all(client, (const uint8_t *)head, (size_t)off, request, t_total,
                             &response->platform_error);
    if (err != XIAOTAI_OK) goto done;

    if (request->source) {
        uint8_t *chunk = client->io_buf;
        memset(chunk, 0, capacity);
        size_t rem = request->source_size;
        while (rem > 0U) {
            size_t produced = 0U;
            err = http_rules_source(request, chunk, rem, &produced);
            if (err != XIAOTAI_OK) goto done;
            err = transport_send_all(client, chunk, produced, request, t_total,
                                     &response->platform_error);
            if (err != XIAOTAI_OK) goto done;
            rem -= produced;
        }
    } else if (request->body && request->body_size > 0U) {
        err = transport_send_all(client, (const uint8_t *)request->body, request->body_size,
                                 request, t_total, &response->platform_error);
        if (err != XIAOTAI_OK) goto done;
    }
    response->timing.send_ms = elapsed_ms(t_send);

    /* Receive HTTP/1.1 status line, headers, and body. */
    const int64_t t_wait = xiaotai_time_us();
    response->stage = XIAOTAI_HTTP_STAGE_RECEIVE;
    uint8_t *rx = client->io_buf;
    size_t rx_len = 0U;
    bool head_done = false;
    bool peer_closes = false;
    bool is_chunked = false;
    bool has_cl = false;
    chunk_decoder_t chunk_dec = {.state = CHUNK_SIZE_HEX};
    int64_t t_recv = 0;

    while (!head_done) {
        size_t got = 0U;
        err = transport_recv_some(client, rx + rx_len, capacity - 1U - rx_len,
                                  request, t_total, &got, &response->platform_error);
        if (err != XIAOTAI_OK) {
            if (err == XIAOTAI_FAIL) response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            goto done;
        }
        if (got == 0U) {
            response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            err = XIAOTAI_FAIL;
            goto done;
        }
        if (rx_len == 0U) {
            t_recv = xiaotai_time_us();
            response->timing.wait_ms = elapsed_ms(t_wait);
        }
        rx_len += got;
        rx[rx_len] = '\0';
        char *sep = strstr((char *)rx, "\r\n\r\n");
        if (sep) {
            *sep = '\0';
            char *line = (char *)rx;
            char *crlf = strstr(line, "\r\n");
            if (crlf) *crlf = '\0';
            const char *sp = strchr(line, ' ');
            response->status = sp ? atoi(sp + 1) : 0;
            if (response->status < 100 || response->status > 599) {
                response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
                err = XIAOTAI_FAIL;
                goto done;
            }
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
                        if (ascii_ieq(line, "Content-Length")) {
                            int64_t parsed_cl = -1;
                            if (!parse_content_length(colon, &parsed_cl) ||
                                (has_cl && response->content_length != parsed_cl)) {
                                response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
                                err = XIAOTAI_FAIL;
                                goto done;
                            }
                            response->content_length = parsed_cl;
                            has_cl = true;
                        } else if (ascii_ieq(line, "Transfer-Encoding")) {
                            if (header_has_chunked(colon)) is_chunked = true;
                        }
                    }
                    line = next ? next + 2 : NULL;
                }
            }
            if (is_chunked) {
                response->content_length = -1;
                has_cl = false;
            }

            const size_t consumed_head = (size_t)((uint8_t *)(sep + 4) - rx);
            const size_t extra = rx_len - consumed_head;
            const bool no_body = (response->status == 204 || response->status == 304 ||
                                  (response->status >= 100 && response->status < 200));
            if (no_body) {
                response->content_length = 0;
                has_cl = true;
                is_chunked = false;
            } else if (extra > 0U) {
                if (is_chunked) {
                    err = chunk_feed(&chunk_dec, response, rx + consumed_head, extra);
                    if (err == XIAOTAI_FAIL) response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY;
                    if (err != XIAOTAI_OK) goto done;
                } else if (has_cl) {
                    const size_t want = (size_t)response->content_length;
                    const size_t take = extra < want ? extra : want;
                    if (take > 0U) {
                        err = http_rules_consume(response, rx + consumed_head, take);
                        if (err != XIAOTAI_OK) goto done;
                    }
                } else {
                    err = http_rules_consume(response, rx + consumed_head, extra);
                    if (err != XIAOTAI_OK) goto done;
                }
            }
            head_done = true;
        } else if (rx_len >= capacity - 1U) {
            response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_HEAD;
            err = XIAOTAI_ERR_INVALID_SIZE;
            goto done;
        }
    }

    for (;;) {
        if (is_chunked) {
            if (chunk_dec.state == CHUNK_DONE) break;
        } else if (has_cl) {
            if ((int64_t)response->size >= response->content_length) break;
        }

        size_t got = 0U;
        err = transport_recv_some(client, rx, capacity, request, t_total,
                                  &got, &response->platform_error);
        if (err != XIAOTAI_OK) {
            if (err == XIAOTAI_FAIL) response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY;
            goto done;
        }
        if (got == 0U) {
            if (is_chunked && chunk_dec.state != CHUNK_DONE) {
                response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED;
                err = XIAOTAI_FAIL;
                goto done;
            }
            if (has_cl && (int64_t)response->size < response->content_length) {
                response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED;
                err = XIAOTAI_FAIL;
                goto done;
            }
            peer_closes = true;
            break;
        }

        if (is_chunked) {
            err = chunk_feed(&chunk_dec, response, rx, got);
            if (err == XIAOTAI_FAIL) response->receive_fault = XIAOTAI_HTTP_RECEIVE_FAULT_BODY;
            if (err != XIAOTAI_OK) goto done;
        } else if (has_cl) {
            const size_t rem = (size_t)(response->content_length - (int64_t)response->size);
            const size_t take = got < rem ? got : rem;
            if (take > 0U) {
                err = http_rules_consume(response, rx, take);
                if (err != XIAOTAI_OK) goto done;
            }
        } else {
            err = http_rules_consume(response, rx, got);
            if (err != XIAOTAI_OK) goto done;
        }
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

    http_release(client);
    return err;
}
