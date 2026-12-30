// SPDX-License-Identifier: MIT
/* Host loopback TCP/UDP unit tests for port/beken/http.c, port/beken/mqtt.c,
 * port/beken/tls_ca.c, and port/beken/clock.c under ASan + UBSan:
 *   - TLS CA: concurrent CA swap while readers hold bk_tls_ca_acquire() (0 UAF).
 *   - HTTP: Content-Length, truncated Content-Length, Transfer-Encoding: chunked
 *     (split reads + extensions + trailers), truncated chunked, I/O timeout,
 *     continuous trickle stream total-deadline enforcement, fcntl failure
 *     propagation, TLS missing CA -> NOT_SUPPORTED, TLS CA verify + handshake timeout.
 *   - MQTT: mqtts:// CA enforcement, CONNECT/CONNACK, SUBSCRIBE/SUBACK dispatch,
 *     fragmented inbound QoS1 PUBLISH + automatic PUBACK, async SEND_QUEUED
 *     outbox draining & outbox_limit_bytes NO_MEM, QoS 2 explicit rejection
 *     (outbound & inbound), unacked QoS 1 retention + reconnect DUP retransmit,
 *     zero callbacks after stop, concurrent TLS SEND_NOW + disconnect/stop UAF test.
 *   - Clock: background clock_service_start() lifecycle + wall-clock sync. */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "bk_internal.h"
#include "clock_internal.h"
#include "wifi_bk.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/http.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/mqtt.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"

#include <driver/aon_rtc.h>
#include <components/log.h>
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
#include <sys/time.h>

void clock_bk_test_shutdown(void);
void mqtt_bk_test_set_next_msg_id(xiaotai_mqtt_t *client, uint16_t next_id);
int _gettimeofday(struct timeval *tv, void *tz);

/* ------------------------------------------- memory & task placement hooks */

static atomic_uint s_mem_internal_allocs;
static atomic_uint s_mem_internal_callocs;
static atomic_uint s_mem_bulk_allocs;
static atomic_uint s_mem_bulk_callocs;
static atomic_uint s_mqtt_task_bulk;
static atomic_uint s_mqtt_task_internal;
static atomic_uint s_ntp_task_bulk;
static atomic_uint s_ntp_task_internal;

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL) atomic_fetch_add(&s_mem_internal_allocs, 1U);
    else if (kind == XIAOTAI_MEM_BULK) atomic_fetch_add(&s_mem_bulk_allocs, 1U);
    return __real_xiaotai_mem_alloc(kind, size);
}

void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_INTERNAL) atomic_fetch_add(&s_mem_internal_callocs, 1U);
    else if (kind == XIAOTAI_MEM_BULK) atomic_fetch_add(&s_mem_bulk_callocs, 1U);
    return __real_xiaotai_mem_calloc(kind, count, size);
}

xiaotai_err_t __real_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task);
xiaotai_err_t __wrap_xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    if (config && config->name) {
        if (strcmp(config->name, "bk_mqtt") == 0) {
            if (config->stack == XIAOTAI_MEM_BULK) atomic_fetch_add(&s_mqtt_task_bulk, 1U);
            else atomic_fetch_add(&s_mqtt_task_internal, 1U);
        } else if (strcmp(config->name, "bk_ntp_svc") == 0) {
            if (config->stack == XIAOTAI_MEM_BULK) atomic_fetch_add(&s_ntp_task_bulk, 1U);
            else atomic_fetch_add(&s_ntp_task_internal, 1U);
        }
    }
    return __real_xiaotai_task_create(config, task);
}

/* ------------------------------------------- mock fcntl + mbedTLS + AON RTC */

#define BK_MOCK_FD_CAP 1024

static atomic_bool s_fail_next_socket;
static atomic_bool s_fail_next_setfl;
static atomic_bool s_fd_nonblock[BK_MOCK_FD_CAP];
static atomic_int s_setfl_ok_calls;
static atomic_int s_setfl_enosys_calls;

int bk_mock_socket(int domain, int type, int protocol)
{
    if (atomic_exchange(&s_fail_next_socket, false)) {
        errno = ENOBUFS;
        return -1;
    }
    int fd = socket(domain, type, protocol);
    if (fd >= 0 && fd < BK_MOCK_FD_CAP) {
        atomic_store(&s_fd_nonblock[fd], false);
    }
    return fd;
}

int bk_mock_close(int fd)
{
    if (fd >= 0 && fd < BK_MOCK_FD_CAP) {
        atomic_store(&s_fd_nonblock[fd], false);
    }
    return close(fd);
}

/* Replicate Armino lwIP 2.1.2 lwip_fcntl() semantics:
 * - F_GETFL returns O_NONBLOCK (1) when nonblocking, 0 otherwise.
 * - F_SETFL accepts ONLY bit 0 (O_NONBLOCK == 1); any other bit (such as
 *   newlib 0x4000, Linux 0x0800, or macOS 0x0004) returns -1 with ENOSYS. */
int bk_mock_fcntl(int fd, int cmd, ...)
{
    va_list ap;
    va_start(ap, cmd);
    int arg = 0;
    if (cmd == F_SETFL) arg = va_arg(ap, int);
    va_end(ap);

    if (cmd == F_GETFL) {
        if (fd < 0) {
            errno = EBADF;
            return -1;
        }
        return (fd < BK_MOCK_FD_CAP && atomic_load(&s_fd_nonblock[fd])) ? O_NONBLOCK : 0;
    }
    if (cmd == F_SETFL) {
        if (atomic_exchange(&s_fail_next_setfl, false)) {
            errno = EIO;
            return -1;
        }
        if ((arg & ~1) != 0) {
            atomic_fetch_add(&s_setfl_enosys_calls, 1);
            errno = ENOSYS;
            return -1;
        }
        int nb = (arg & 1) ? 1 : 0;
        if (ioctl(fd, FIONBIO, &nb) != 0) {
            return -1;
        }
        if (fd >= 0 && fd < BK_MOCK_FD_CAP) {
            atomic_store(&s_fd_nonblock[fd], nb != 0);
        }
        atomic_fetch_add(&s_setfl_ok_calls, 1);
        return 0;
    }
    errno = ENOSYS;
    return -1;
}

/* Mock socket I/O fault-injection layer for BK7258 SMP global-errno race tests.
 * Server/broker helper threads call POSIX send/recv directly; only code under
 * test calls lwip_* macros mapped here. */
static _Thread_local unsigned s_sock_warnings;
static _Thread_local char s_sock_warning[128];

void bk_mock_log_warn(const char *tag, const char *fmt, ...)
{
    if (strcmp(tag, "bk_sock") != 0) return;
    va_list args;
    va_start(args, fmt);
    vsnprintf(s_sock_warning, sizeof(s_sock_warning), fmt, args);
    va_end(args);
    ++s_sock_warnings;
    errno = EINVAL; /* A diagnostic must never change the reported error. */
}

static void expect_socket_warning(const char *op, int err, const char *source)
{
    char name[16], src[16];
    int fd, ret, code;
    char extra;
    assert(s_sock_warnings == 1U);
    assert(sscanf(s_sock_warning, "op=%15s fd=%d ret=%d err=%d src=%15s %c",
                  name, &fd, &ret, &code, src, &extra) == 5);
    assert(strcmp(name, op) == 0 && code == err);
    assert(ret == (strcmp(op, "idle") == 0 ? 1 : -1));
    assert(!source || strcmp(src, source) == 0);
    assert(strcmp(op, "socket") == 0 ? fd == -1 : fd >= 0);
}

int bk_mock_getaddrinfo(const char *node, const char *service,
                        const struct addrinfo *hints, struct addrinfo **res)
{
    if (node && strcmp(node, "resolve.invalid") == 0) {
        errno = EAGAIN;
        return EAI_MEMORY;
    }
    return getaddrinfo(node, service, hints, res);
}

static struct {
    atomic_int recv_calls;
    atomic_int send_calls;
    atomic_int recv_inject_count;
    atomic_int recv_inject_errno;
    atomic_int recv_inject_so_error;     /* <0 disabled; >=0 arm so_error_override when recv fault fires */
    atomic_int send_inject_count;
    atomic_int send_inject_errno;
    atomic_int send_inject_eintr_so_error; /* <0 disabled; >=0 arm select EINTR + SO_ERROR when send fault fires */
    atomic_llong send_inject_until_us;   /* <=0 disabled; >0 fail send with send_inject_errno until deadline */
    atomic_int connect_clobber_errno;    /* <0 disabled; >=0 force -1 with this errno after real connect */
    atomic_int connect_sync_fail_errno;  /* <0 disabled; >=0 skip real connect and return -1 with this errno */
    atomic_int so_error_override;        /* -2 passthrough; -1 is lwIP ERR_IF */
    atomic_int so_error_reads;
    atomic_int eof_clobber_errno;        /* <0 disabled; >=0 set errno on recv()==0 */
    atomic_bool select_force_except;     /* only efds set */
    atomic_bool select_force_rw_except;  /* both rfds/wfds AND efds set (matches BK-AVDK err_tcp) */
    atomic_bool select_force_rfds_only;  /* only rfds set (efds cleared) for MSG_PEEK coverage */
    atomic_int select_eintr_count;       /* >0 force select() -> -1 / EINTR (consume-once per call) */
    atomic_int select_eintr_so_error;    /* <0 disabled; >=0 arm so_error_override when select EINTR fires */
    atomic_bool peername_force_enotconn; /* force lwip_getpeername() -> -1 / ENOTCONN */
} s_sock_fault = {
    .connect_clobber_errno = -1,
    .connect_sync_fail_errno = -1,
    .recv_inject_so_error = -1,
    .send_inject_eintr_so_error = -1,
    .so_error_override = -2,
    .eof_clobber_errno = -1,
    .select_eintr_so_error = -1,
};

static void sock_fault_reset(void)
{
    s_sock_warnings = 0U;
    atomic_store(&s_sock_fault.recv_calls, 0);
    atomic_store(&s_sock_fault.send_calls, 0);
    atomic_store(&s_sock_fault.recv_inject_count, 0);
    atomic_store(&s_sock_fault.recv_inject_errno, 0);
    atomic_store(&s_sock_fault.recv_inject_so_error, -1);
    atomic_store(&s_sock_fault.send_inject_count, 0);
    atomic_store(&s_sock_fault.send_inject_errno, 0);
    atomic_store(&s_sock_fault.send_inject_eintr_so_error, -1);
    atomic_store(&s_sock_fault.send_inject_until_us, 0LL);
    atomic_store(&s_sock_fault.connect_clobber_errno, -1);
    atomic_store(&s_sock_fault.connect_sync_fail_errno, -1);
    atomic_store(&s_sock_fault.so_error_override, -2);
    atomic_store(&s_sock_fault.so_error_reads, 0);
    atomic_store(&s_sock_fault.eof_clobber_errno, -1);
    atomic_store(&s_sock_fault.select_force_except, false);
    atomic_store(&s_sock_fault.select_force_rw_except, false);
    atomic_store(&s_sock_fault.select_force_rfds_only, false);
    atomic_store(&s_sock_fault.select_eintr_count, 0);
    atomic_store(&s_sock_fault.select_eintr_so_error, -1);
    atomic_store(&s_sock_fault.peername_force_enotconn, false);
}

int bk_mock_connect(int fd, const struct sockaddr *addr, socklen_t addrlen)
{
    const int sync_fail = atomic_exchange(&s_sock_fault.connect_sync_fail_errno, -1);
    if (sync_fail >= 0) {
        /* Simulate BK-AVDK synchronous connect failure (e.g. ERR_RTE leaving pcb==CLOSED)
         * whose global errno was overwritten by another SMP core to sync_fail (e.g. 0). */
        errno = sync_fail;
        return -1;
    }
    const int rc = connect(fd, addr, addrlen);
    const int saved = errno;
    const int clobber = atomic_exchange(&s_sock_fault.connect_clobber_errno, -1);
    if (clobber >= 0 && (rc == 0 || (rc < 0 && saved == EINPROGRESS))) {
        /* On BK-AVDK lwIP, lwip_getpeername() already returns 0 during SYN_SENT,
         * whereas Linux returns ENOTCONN until loopback SYN-ACK finishes. Wait
         * briefly for loopback establishment so getpeername() matches lwIP semantics
         * while still returning -1 with clobbered errno to the caller. */
        if (rc < 0 && saved == EINPROGRESS) {
            fd_set wfds;
            FD_ZERO(&wfds);
            FD_SET(fd, &wfds);
            struct timeval tv = {.tv_sec = 0, .tv_usec = 50000};
            (void)select(fd + 1, NULL, &wfds, NULL, &tv);
        }
        errno = clobber;
        return -1;
    }
    errno = saved;
    return rc;
}

ssize_t bk_mock_send(int fd, const void *buf, size_t len, int flags)
{
    atomic_fetch_add(&s_sock_fault.send_calls, 1);
    const long long until_us = atomic_load(&s_sock_fault.send_inject_until_us);
    if (until_us > 0LL && (long long)xiaotai_time_us() < until_us) {
        errno = atomic_load(&s_sock_fault.send_inject_errno);
        return -1;
    }
    int cur = atomic_load(&s_sock_fault.send_inject_count);
    while (cur > 0) {
        if (atomic_compare_exchange_weak(&s_sock_fault.send_inject_count, &cur, cur - 1)) {
            const int arm_eintr_so = atomic_exchange(&s_sock_fault.send_inject_eintr_so_error, -1);
            if (arm_eintr_so >= 0) {
                atomic_store(&s_sock_fault.select_eintr_so_error, arm_eintr_so);
                atomic_store(&s_sock_fault.select_eintr_count, 1);
            }
            errno = atomic_load(&s_sock_fault.send_inject_errno);
            return -1;
        }
    }
    return send(fd, buf, len, flags);
}

ssize_t bk_mock_recv(int fd, void *buf, size_t len, int flags)
{
    atomic_fetch_add(&s_sock_fault.recv_calls, 1);
    int cur = atomic_load(&s_sock_fault.recv_inject_count);
    while (cur > 0) {
        if (atomic_compare_exchange_weak(&s_sock_fault.recv_inject_count, &cur, cur - 1)) {
            const int arm_so = atomic_exchange(&s_sock_fault.recv_inject_so_error, -1);
            if (arm_so >= 0) {
                atomic_store(&s_sock_fault.so_error_override, arm_so);
            }
            errno = atomic_load(&s_sock_fault.recv_inject_errno);
            return -1;
        }
    }
    const ssize_t n = recv(fd, buf, len, flags);
    if (n == 0) {
        const int eof_err = atomic_load(&s_sock_fault.eof_clobber_errno);
        if (eof_err >= 0) errno = eof_err;
    }
    return n;
}

int bk_mock_select(int nfds, fd_set *rfds, fd_set *wfds, fd_set *efds, struct timeval *tv)
{
    if (rfds || wfds) {
        int eintr_cur = atomic_load(&s_sock_fault.select_eintr_count);
        while (eintr_cur > 0) {
            if (atomic_compare_exchange_weak(&s_sock_fault.select_eintr_count, &eintr_cur, eintr_cur - 1)) {
                const int arm_so = atomic_exchange(&s_sock_fault.select_eintr_so_error, -1);
                if (arm_so >= 0) {
                    atomic_store(&s_sock_fault.so_error_override, arm_so);
                }
                errno = EINTR;
                return -1;
            }
        }
    }
    if (rfds && atomic_load(&s_sock_fault.select_force_rfds_only)) {
        if (wfds) FD_ZERO(wfds);
        if (efds) FD_ZERO(efds);
        return 1;
    }
    if (efds && atomic_load(&s_sock_fault.select_force_rw_except)) {
        /* Mirror BK-AVDK err_tcp(): leaves rfds/wfds AND efds all set! */
        return 1;
    }
    if (efds && atomic_load(&s_sock_fault.select_force_except)) {
        if (rfds) FD_ZERO(rfds);
        if (wfds) FD_ZERO(wfds);
        return 1;
    }
    return select(nfds, rfds, wfds, efds, tv);
}

int bk_mock_getsockopt(int fd, int level, int optname, void *optval, socklen_t *optlen)
{
    if (level == SOL_SOCKET && optname == SO_ERROR && optval && optlen && *optlen >= sizeof(int)) {
        int cur = atomic_load(&s_sock_fault.so_error_override);
        if (cur != -2) {
            atomic_fetch_add(&s_sock_fault.so_error_reads, 1);
            /* Mirror BK-AVDK lwIP netconn_err(): consume once. */
            if (cur != 0) {
                cur = atomic_exchange(&s_sock_fault.so_error_override, 0);
            }
            *(int *)optval = cur;
            *optlen = sizeof(int);
            return 0;
        }
    }
    return getsockopt(fd, level, optname, optval, optlen);
}

int bk_mock_getpeername(int fd, struct sockaddr *addr, socklen_t *addrlen)
{
    if (atomic_load(&s_sock_fault.peername_force_enotconn)) {
        errno = ENOTCONN;
        return -1;
    }
    return getpeername(fd, addr, addrlen);
}

#define MOCK_TLS_LIVE_MAGIC 0x544C534DU

static struct {
    atomic_int ca_parse_calls;
    atomic_int ca_chain_calls;
    atomic_int authmode_required_calls;
    atomic_bool stall_handshake;
    atomic_bool fail_next_ssl_write;
    atomic_int uaf_faults;
    atomic_int concurrent_ssl_faults;
    atomic_bool ssl_in_use;
    _Atomic int64_t rtc_unix_ms;
    atomic_int rtc_get_calls;
    _Atomic bk_err_t rtc_get_next_err;
    uint8_t pending_rx[64];
    atomic_size_t pending_rx_pos;
    atomic_size_t pending_rx_len;
    atomic_bool check_pending_only; /* expose via mbedtls_ssl_check_pending() even when bytes_avail==0 */
} s_tls;

uint32_t xiaotai_random(void) { return 0xCAFEBABEU; }
uint64_t bk_aon_rtc_get_us(void) { return (uint64_t)xiaotai_time_us(); }

bk_err_t bk_rtc_gettimeofday(struct timeval *tv, void *ptz)
{
    (void)ptz;
    atomic_fetch_add(&s_tls.rtc_get_calls, 1);
    const bk_err_t rc = atomic_exchange(&s_tls.rtc_get_next_err, BK_OK);
    if (rc != BK_OK) return rc;
    assert(tv != NULL);
    const int64_t ms = atomic_load(&s_tls.rtc_unix_ms);
    tv->tv_sec = (time_t)(ms / 1000);
    tv->tv_usec = (suseconds_t)((ms % 1000) * 1000);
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
    /* Touch every byte so ASan catches any UAF on concurrent CA swap! */
    volatile unsigned char sum = 0U;
    for (size_t i = 0U; i < buflen; ++i) sum ^= buf[i];
    (void)sum;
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
    const size_t plen = atomic_load_explicit(&s_tls.pending_rx_len, memory_order_acquire);
    const size_t ppos = atomic_load_explicit(&s_tls.pending_rx_pos, memory_order_acquire);
    if (ppos < plen) {
        const size_t avail = plen - ppos;
        const size_t take = len < avail ? len : avail;
        memcpy(buf, s_tls.pending_rx + ppos, take);
        atomic_store_explicit(&s_tls.pending_rx_pos, ppos + take, memory_order_release);
        atomic_store(&s_tls.ssl_in_use, false);
        return (int)take;
    }
    const int n = ssl->f_recv(ssl->bio_ctx, buf, len);
    atomic_store(&s_tls.ssl_in_use, false);
    return n;
}
size_t mbedtls_ssl_get_bytes_avail(const mbedtls_ssl_context *ssl)
{
    if (!ssl || ssl->magic != MOCK_TLS_LIVE_MAGIC) return 0U;
    if (atomic_load(&s_tls.check_pending_only)) return 0U;
    const size_t plen = atomic_load_explicit(&s_tls.pending_rx_len, memory_order_acquire);
    const size_t ppos = atomic_load_explicit(&s_tls.pending_rx_pos, memory_order_acquire);
    return plen > ppos ? (plen - ppos) : 0U;
}
int mbedtls_ssl_check_pending(const mbedtls_ssl_context *ssl)
{
    if (!ssl || ssl->magic != MOCK_TLS_LIVE_MAGIC) return 0;
    const size_t plen = atomic_load_explicit(&s_tls.pending_rx_len, memory_order_acquire);
    const size_t ppos = atomic_load_explicit(&s_tls.pending_rx_pos, memory_order_acquire);
    return plen > ppos ? 1 : 0;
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
    if (atomic_exchange(&s_tls.fail_next_ssl_write, false)) {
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

static bool send_all_fd(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0U;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n <= 0) return false;
        sent += (size_t)n;
    }
    return true;
}

/* ----------------------------------------------------- P1-4 TLS CA UAF test */

static atomic_bool s_ca_swap_stop;
static void *ca_swapper_thread(void *arg)
{
    (void)arg;
    static const char kCaA[] = "-----BEGIN CERTIFICATE-----\nMOCK_CA_AAA_111\n-----END CERTIFICATE-----\n";
    static const char kCaB[] = "-----BEGIN CERTIFICATE-----\nMOCK_CA_BBB_222_LONGER\n-----END CERTIFICATE-----\n";
    int n = 0;
    while (!atomic_load(&s_ca_swap_stop)) {
        const char *pem = (n++ & 1) ? kCaA : kCaB;
        assert(xiaotai_bk_tls_set_ca_pem(pem, strlen(pem) + 1U) == XIAOTAI_OK);
    }
    return NULL;
}

static void test_tls_ca_concurrent_swap(void)
{
    static const char kCaInit[] = "-----BEGIN CERTIFICATE-----\nINIT\n-----END CERTIFICATE-----\n";
    assert(xiaotai_bk_tls_set_ca_pem(kCaInit, sizeof(kCaInit)) == XIAOTAI_OK);
    atomic_store(&s_ca_swap_stop, false);
    pthread_t tid;
    assert(pthread_create(&tid, NULL, ca_swapper_thread, NULL) == 0);

    for (int i = 0; i < 400; ++i) {
        const char *pem = NULL;
        size_t len = 0U;
        bk_tls_ca_t *ref = bk_tls_ca_acquire(&pem, &len);
        assert(ref != NULL && pem != NULL && len > 10U && pem[len - 1U] == '\0');
        /* Hold borrowed snapshot across concurrent swaps & read every byte (ASan checks UAF). */
        if ((i % 20) == 0) xiaotai_delay_ms(1U);
        assert(strncmp(pem, "-----BEGIN CERTIFICATE-----", 27U) == 0);
        bk_tls_ca_release(ref);
    }
    atomic_store(&s_ca_swap_stop, true);
    pthread_join(tid, NULL);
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
        (void)xiaotai_signal_take(&s->release_stall, 2000U);
        close(cfd);
        return NULL;
    }

    char req[1024];
    (void)recv(cfd, req, sizeof(req), 0);

    if (s->mode == 0) {
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nhello world";
        (void)send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 1) {
        const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 20\r\nConnection: close\r\n\r\nshort";
        (void)send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 2) {
        const char *p1 = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5;ext=1\r\nhe";
        const char *p2 = "llo\r\n6\r\n world\r\n0\r\nX-Trailer: ok\r\n\r\n";
        (void)send_all_fd(cfd, p1, strlen(p1));
        xiaotai_delay_ms(10U);
        (void)send_all_fd(cfd, p2, strlen(p2));
    } else if (s->mode == 3) {
        const char *resp = "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n5\r\nhello\r\n";
        (void)send_all_fd(cfd, resp, strlen(resp));
    } else if (s->mode == 4) {
        (void)xiaotai_signal_take(&s->release_stall, 2000U);
    } else if (s->mode == 6) {
        /* P1-6 continuous trickle stream: socket stays continuously readable
         * every 4 ms so recv never sees EAGAIN, testing total deadline enforcement! */
        const char *hdr = "HTTP/1.1 200 OK\r\nContent-Length: 10000\r\nConnection: close\r\n\r\n";
        (void)send_all_fd(cfd, hdr, strlen(hdr));
        for (int i = 0; i < 200; ++i) {
            const char b = 'x';
            if (!send_all_fd(cfd, &b, 1U)) break;
            xiaotai_delay_ms(4U);
        }
    }
    close(cfd);
    return NULL;
}

typedef struct {
    xiaotai_http_t *cli;
    xiaotai_signal_t *accepted;
} http_cancel_arg_t;

static void *http_cancel_thread(void *arg)
{
    http_cancel_arg_t *c = (http_cancel_arg_t *)arg;
    (void)xiaotai_signal_take(c->accepted, 2000U);
    xiaotai_delay_ms(10U);
    /* Busy calls must preserve validation precedence and leave the active request intact. */
    xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_GET, .timeout_ms = 500U};
    xiaotai_http_response_t resp = {0};
    assert(xiaotai_http_perform(c->cli, &req, &resp) == XIAOTAI_ERR_INVALID_ARG);
    req.url = "http://127.0.0.1/busy";
    assert(xiaotai_http_perform(c->cli, &req, &resp) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_http_cancel(c->cli);
    return NULL;
}

static void test_http(void)
{
    static const char kTestCa[] = "-----BEGIN CERTIFICATE-----\nMOCKCA\n-----END CERTIFICATE-----\n";
    xiaotai_http_t *cli = NULL;
    const unsigned int_a_before = atomic_load(&s_mem_internal_allocs);
    const unsigned int_c_before = atomic_load(&s_mem_internal_callocs);
    const unsigned bulk_c_before = atomic_load(&s_mem_bulk_callocs);
    assert(xiaotai_http_create(NULL, &cli) == XIAOTAI_OK && cli != NULL);
    /* xiaotai_http_t MUST reside in XIAOTAI_MEM_BULK (0 internal SRAM allocs). */
    assert(atomic_load(&s_mem_internal_allocs) == int_a_before);
    assert(atomic_load(&s_mem_internal_callocs) == int_c_before);
    assert(atomic_load(&s_mem_bulk_callocs) == bulk_c_before + 1U);

    /* 1. https:// without CA configured -> XIAOTAI_ERR_NOT_SUPPORTED. */
    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    assert(!xiaotai_bk_tls_has_ca());
    uint8_t body[256] = {0};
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

    /* 6. I/O idle timeout enforcement. */
    srv.mode = 4;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.timeout_ms = 80U;
    req.io_timeout_ms = 50U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_signal_give(&srv.release_stall);
    pthread_join(tid, NULL);

    /* 7. P1-6 Continuous trickle stream MUST still abort at total timeout_ms! */
    srv.mode = 6;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.timeout_ms = 70U;
    req.io_timeout_ms = 50U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    const int64_t t_trickle = xiaotai_time_us();
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_TIMEOUT);
    assert((xiaotai_time_us() - t_trickle) / 1000 < 400);
    pthread_join(tid, NULL);

    /* 8. P1-6 Nonblocking fcntl(F_SETFL) failure MUST fail cleanly (not silently continue). */
    sock_fault_reset();
    atomic_store(&s_fail_next_setfl, true);
    req.timeout_ms = 500U;
    req.io_timeout_ms = 0U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
    assert(resp.stage == XIAOTAI_HTTP_STAGE_CONNECT);
    assert(resp.platform_error == EIO);
    expect_socket_warning("fcntl", EIO, "hint");
    sock_fault_reset();
    atomic_store(&s_fail_next_socket, true);
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
    assert(resp.platform_error == ENOBUFS);
    expect_socket_warning("socket", ENOBUFS, "hint");

    /* 9. HTTPS with CA installed: verifies CA parse + authmode REQUIRED + handshake timeout. */
    const unsigned ca_int_before = atomic_load(&s_mem_internal_allocs);
    const unsigned ca_bulk_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);
    assert(atomic_load(&s_mem_internal_allocs) == ca_int_before);
    assert(atomic_load(&s_mem_bulk_allocs) == ca_bulk_before + 1U);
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

    /* 10. HTTPS handshake deadline timeout. */
    atomic_store(&s_tls.stall_handshake, true);
    srv.mode = 5;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    req.timeout_ms = 80U;
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_TIMEOUT);
    atomic_store(&s_tls.stall_handshake, false);
    xiaotai_signal_give(&srv.release_stall);
    pthread_join(tid, NULL);

    /* 11. xiaotai_http_cancel() aborts an active request cleanly (PSRAM-safe state guard). */
    while (xiaotai_signal_take(&srv.accepted, 0U)) {}
    while (xiaotai_signal_take(&srv.release_stall, 0U)) {}
    xiaotai_http_cancel(cli); /* No-op when idle: next perform starts normally. */
    srv.mode = 4;
    snprintf(url, sizeof(url), "http://127.0.0.1:%u/cancel", (unsigned)port);
    req.url = url;
    req.timeout_ms = 2000U;
    req.io_timeout_ms = 2000U;
    assert(pthread_create(&tid, NULL, http_server_thread, &srv) == 0);
    http_cancel_arg_t carg = {.cli = cli, .accepted = &srv.accepted};
    pthread_t ctid;
    assert(pthread_create(&ctid, NULL, http_cancel_thread, &carg) == 0);
    resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
    assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_signal_give(&srv.release_stall);
    pthread_join(ctid, NULL);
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
    xiaotai_signal_t proto_err;
    atomic_bool stopped_flag;
    atomic_int callbacks_after_stop;
    atomic_int data_events;
    atomic_int pub_events;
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
    if (atomic_load_explicit(&o->stopped_flag, memory_order_acquire)) {
        atomic_fetch_add(&o->callbacks_after_stop, 1);
    }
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
        atomic_fetch_add(&o->data_events, 1);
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
        atomic_fetch_add(&o->pub_events, 1);
        xiaotai_signal_give(&o->published);
        break;
    case XIAOTAI_MQTT_ERROR:
        if (ev->error == XIAOTAI_MQTT_ERROR_PROTOCOL) {
            xiaotai_signal_give(&o->proto_err);
        }
        break;
    default:
        break;
    }
}

typedef enum {
    BROKER_NORMAL = 0,
    BROKER_DROP_UAF,
    BROKER_QOS1_RETRANSMIT,
    BROKER_INBOUND_QOS2,
    BROKER_MID_WRAP_INTERLEAVE,
} broker_mode_t;

typedef struct {
    int lfd;
    broker_mode_t mode;
    atomic_bool saw_puback;
    atomic_bool saw_dup_retransmit;
    atomic_int pub_received;
    uint16_t first_pub_mid;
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

    if (b->mode == BROKER_QOS1_RETRANSMIT) {
        /* Connection 1: receive QoS1 PUBLISH, close WITHOUT sending PUBACK! */
        int cfd1 = accept(b->lfd, NULL, NULL);
        if (cfd1 < 0) return NULL;
        uint8_t h[2], body[256];
        if (recv_exact_fd(cfd1, h, 2U) != 0 || recv_exact_fd(cfd1, body, h[1]) != 0) {
            close(cfd1); return NULL;
        }
        const uint8_t connack[4] = {0x20U, 0x02U, 0x00U, 0x00U};
        (void)send_all_fd(cfd1, connack, sizeof(connack));
        if (recv_exact_fd(cfd1, h, 2U) == 0 && (h[0] >> 4) == 3U &&
            recv_exact_fd(cfd1, body, h[1]) == 0) {
            const size_t tlen = ((size_t)body[0] << 8) | body[1];
            b->first_pub_mid = (uint16_t)(((uint16_t)body[2U + tlen] << 8) | body[3U + tlen]);
        }
        close(cfd1); /* Drop connection before PUBACK! */

        /* Connection 2 (reconnect): expect DUP=1 retransmission of same mid, then reply PUBACK! */
        int cfd2 = accept(b->lfd, NULL, NULL);
        if (cfd2 < 0) return NULL;
        if (recv_exact_fd(cfd2, h, 2U) != 0 || recv_exact_fd(cfd2, body, h[1]) != 0) {
            close(cfd2); return NULL;
        }
        (void)send_all_fd(cfd2, connack, sizeof(connack));
        if (recv_exact_fd(cfd2, h, 2U) == 0 && (h[0] >> 4) == 3U &&
            recv_exact_fd(cfd2, body, h[1]) == 0) {
            const bool dup = ((h[0] & 0x08U) != 0U);
            const size_t tlen = ((size_t)body[0] << 8) | body[1];
            const uint16_t mid = (uint16_t)(((uint16_t)body[2U + tlen] << 8) | body[3U + tlen]);
            if (dup && mid == b->first_pub_mid) {
                atomic_store(&b->saw_dup_retransmit, true);
                const uint8_t puback[4] = {0x40U, 0x02U, (uint8_t)(mid >> 8), (uint8_t)(mid & 0xFFU)};
                (void)send_all_fd(cfd2, puback, sizeof(puback));
            }
        }
        /* Wait until client stops and closes socket. */
        while (recv(cfd2, h, 1U, 0) > 0) {}
        close(cfd2);
        return NULL;
    }

    int cfd = accept(b->lfd, NULL, NULL);
    if (cfd < 0) return NULL;

    uint8_t h[2], body[256];
    if (recv_exact_fd(cfd, h, 2U) != 0 || h[0] != 0x10U) { close(cfd); return NULL; }
    if (recv_exact_fd(cfd, body, h[1]) != 0) { close(cfd); return NULL; }
    const uint8_t connack[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    (void)send_all_fd(cfd, connack, sizeof(connack));

    if (b->mode == BROKER_INBOUND_QOS2) {
        /* Push an unsupported inbound QoS 2 PUBLISH (fixed header 0x34). */
        const uint8_t qos2_pub[] = {0x34U, 0x09U, 0x00U, 0x03U, 'a', '/', 'b', 0x00U, 0x07U, 'h', 'i'};
        (void)send_all_fd(cfd, qos2_pub, sizeof(qos2_pub));
        while (recv(cfd, h, 1U, 0) > 0) {}
        close(cfd);
        return NULL;
    }

    if (b->mode == BROKER_DROP_UAF) {
        xiaotai_delay_ms(30U);
        close(cfd);
        return NULL;
    }

    for (;;) {
        if (recv_exact_fd(cfd, h, 2U) != 0) break;
        const uint8_t ptype = (uint8_t)(h[0] >> 4);
        const size_t rem = h[1];
        if (rem > sizeof(body) || (rem > 0U && recv_exact_fd(cfd, body, rem) != 0)) break;

        if (ptype == 8U) { /* SUBSCRIBE -> SUBACK + fragmented QoS1 PUBLISH */
            const uint8_t suback[5] = {0x90U, 0x03U, body[0], body[1], 0x01U};
            (void)send_all_fd(cfd, suback, sizeof(suback));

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
            (void)send_all_fd(cfd, pub, pos);
        } else if (ptype == 4U) {
            if (rem == 2U && body[0] == 0x00U && body[1] == 0x2AU) {
                atomic_store(&b->saw_puback, true);
            }
        } else if (ptype == 3U) {
            atomic_fetch_add(&b->pub_received, 1);
            const uint8_t qos = (uint8_t)((h[0] >> 1) & 3U);
            const size_t tlen = ((size_t)body[0] << 8) | body[1];
            if (qos == 1U && 2U + tlen + 2U <= rem) {
                const uint16_t mid =
                    (uint16_t)(((uint16_t)body[2U + tlen] << 8) | body[3U + tlen]);
                if (b->mode == BROKER_MID_WRAP_INTERLEAVE) {
                    /* Hold PUBACK for mid==1 and mid==0xFFFF until topic "t/f"
                     * arrives, then flush delayed + duplicate PUBACKs. */
                    if (tlen == 3U && memcmp(body + 2U, "t/f", 3U) == 0) {
                        const uint8_t ack_ffff[4] = {0x40U, 0x02U, 0xFFU, 0xFFU};
                        const uint8_t ack_1[4] = {0x40U, 0x02U, 0x00U, 0x01U};
                        const uint8_t ack_cur[4] = {0x40U, 0x02U, body[2U + tlen], body[3U + tlen]};
                        (void)send_all_fd(cfd, ack_ffff, sizeof(ack_ffff));
                        (void)send_all_fd(cfd, ack_1, sizeof(ack_1));
                        (void)send_all_fd(cfd, ack_1, sizeof(ack_1)); /* duplicate late PUBACK */
                        (void)send_all_fd(cfd, ack_cur, sizeof(ack_cur));
                    } else if (mid != 1U && mid != 0xFFFFU) {
                        const uint8_t puback[4] = {0x40U, 0x02U, body[2U + tlen], body[3U + tlen]};
                        (void)send_all_fd(cfd, puback, sizeof(puback));
                    }
                } else {
                    const uint8_t puback[4] = {0x40U, 0x02U, body[2U + tlen], body[3U + tlen]};
                    (void)send_all_fd(cfd, puback, sizeof(puback));
                }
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

    /* 2. Normal flow + outbound QoS 2 rejection + no callbacks after stop. */
    uint16_t port = 0U;
    int lfd = make_listener(&port);
    mqtt_broker_t broker = {.lfd = lfd, .mode = BROKER_NORMAL};
    assert(xiaotai_signal_init(&obs.connected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.subscribed) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.data_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.published) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.proto_err) == XIAOTAI_OK);

    pthread_t btid;
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);

    char uri[64];
    snprintf(uri, sizeof(uri), "mqtt://127.0.0.1:%u", (unsigned)port);
    xiaotai_mqtt_config_t cfg = {
        .uri = uri,
        .client_id = "xt_client_1",
        .rx_buffer_bytes = 16U,
        .outbox_limit_bytes = 64U,
        .handler = mqtt_handler,
        .ctx = &obs,
    };
    const xiaotai_mqtt_create_options_t opts_no_reconn = {
        .struct_size = sizeof(opts_no_reconn),
        .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED,
    };
    const unsigned mqtt_int_c_before = atomic_load(&s_mem_internal_callocs);
    const unsigned mqtt_bulk_c_before = atomic_load(&s_mem_bulk_callocs);
    const unsigned mqtt_bulk_a_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK && cli != NULL);
    /* xiaotai_mqtt_t (calloc) and rx_buf (alloc) MUST use XIAOTAI_MEM_BULK. */
    assert(atomic_load(&s_mem_internal_callocs) == mqtt_int_c_before);
    assert(atomic_load(&s_mem_bulk_callocs) == mqtt_bulk_c_before + 1U);
    assert(atomic_load(&s_mem_bulk_allocs) == mqtt_bulk_a_before + 1U);

    const unsigned mqtt_connect_int_before = atomic_load(&s_mem_internal_allocs);
    const unsigned mqtt_connect_bulk_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));
    /* bk_mqtt task stack and CONNECT packet buffer MUST use XIAOTAI_MEM_BULK. */
    assert(atomic_load(&s_mqtt_task_bulk) >= 1U);
    assert(atomic_load(&s_mqtt_task_internal) == 0U);
    assert(atomic_load(&s_mem_internal_allocs) == mqtt_connect_int_before);
    assert(atomic_load(&s_mem_bulk_allocs) >= mqtt_connect_bulk_before + 1U);

    /* Outbound QoS 2 MUST be explicitly rejected (subscribe: NOT_SUPPORTED, publish: INVALID_ARG per mqtt_config.c). */
    const xiaotai_mqtt_topic_t qos2_top = {.topic = "q2/t", .qos = 2U};
    assert(xiaotai_mqtt_subscribe(cli, &qos2_top, 1U, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_mqtt_publish(cli, "q2/t", "hi", 2U, 2U, XIAOTAI_MQTT_SEND_QUEUED, NULL) ==
           XIAOTAI_ERR_INVALID_ARG);

    /* Subscribe + SUBACK + fragmented inbound QoS 1 PUBLISH + PUBACK. */
    const xiaotai_mqtt_topic_t top = {.topic = "cmd/test", .qos = 1U};
    int32_t sub_mid = 0;
    const unsigned sub_int_before = atomic_load(&s_mem_internal_allocs);
    const unsigned sub_bulk_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_mqtt_subscribe(cli, &top, 1U, &sub_mid) == XIAOTAI_OK && sub_mid > 0);
    assert(atomic_load(&s_mem_internal_allocs) == sub_int_before);
    assert(atomic_load(&s_mem_bulk_allocs) >= sub_bulk_before + 1U);
    assert(xiaotai_signal_take(&obs.subscribed, 2000U));
    assert(obs.sub_mid == sub_mid && obs.sub_granted == 1U);
    assert(xiaotai_signal_take(&obs.data_done, 2000U));
    assert(obs.rx_frags >= 3 && obs.rx_total == 40U);

    /* Outbox limit enforcement + async SEND_QUEUED -> PUBACK. */
    uint8_t big[80] = {0};
    int32_t dummy_mid = 99;
    assert(xiaotai_mqtt_publish(cli, "t/big", big, sizeof(big), 1U,
                                XIAOTAI_MQTT_SEND_QUEUED, &dummy_mid) == XIAOTAI_ERR_NO_MEM);
    assert(dummy_mid == 0);
    int32_t pub_mid = 0;
    const unsigned pubq_int_before = atomic_load(&s_mem_internal_allocs);
    const unsigned pubq_bulk_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_mqtt_publish(cli, "t/q", "hello", 5U, 1U,
                                XIAOTAI_MQTT_SEND_QUEUED, &pub_mid) == XIAOTAI_OK && pub_mid > 0);
    assert(atomic_load(&s_mem_internal_allocs) == pubq_int_before);
    assert(atomic_load(&s_mem_bulk_allocs) >= pubq_bulk_before + 1U);
    assert(xiaotai_signal_take(&obs.published, 2000U));
    assert(obs.pub_mid == pub_mid && atomic_load(&broker.saw_puback));

    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    atomic_store_explicit(&obs.stopped_flag, true, memory_order_release);
    xiaotai_delay_ms(20U);
    assert(atomic_load(&obs.callbacks_after_stop) == 0);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    /* 3. P1-5 Unacknowledged QoS 1 retention & automatic DUP=1 retransmit on reconnect! */
    atomic_store(&obs.stopped_flag, false);
    broker.mode = BROKER_QOS1_RETRANSMIT;
    broker.first_pub_mid = 0U;
    atomic_store(&broker.saw_dup_retransmit, false);
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);

    cfg.reconnect_ms = 20U;
    cfg.rx_buffer_bytes = 256U;
    cfg.outbox_limit_bytes = 256U;
    assert(xiaotai_mqtt_create(&cfg, &cli) == XIAOTAI_OK); /* AUTO reconnect */
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));
    pub_mid = 0;
    assert(xiaotai_mqtt_publish(cli, "t/qos1", "persist", 7U, 1U,
                                XIAOTAI_MQTT_SEND_QUEUED, &pub_mid) == XIAOTAI_OK && pub_mid > 0);
    assert(xiaotai_signal_take(&obs.connected, 3000U)); /* reconnect before DUP retransmit */
    assert(xiaotai_signal_take(&obs.published, 3000U));
    assert(obs.pub_mid == pub_mid && atomic_load(&broker.saw_dup_retransmit));
    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    /* 4. P1-5 Inbound QoS 2 MUST trigger PROTOCOL error and NOT deliver XIAOTAI_MQTT_DATA! */
    atomic_store(&obs.data_events, 0);
    broker.mode = BROKER_INBOUND_QOS2;
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));
    assert(xiaotai_signal_take(&obs.proto_err, 2000U));
    assert(atomic_load(&obs.data_events) == 0);
    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    /* 5. Concurrent TLS SEND_NOW + sudden disconnect + stop() UAF stress test. */
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);
    snprintf(uri, sizeof(uri), "mqtts://127.0.0.1:%u", (unsigned)port);
    cfg.uri = uri;
    broker.mode = BROKER_DROP_UAF;
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));

    writer_arg_t warg = {.cli = cli};
    atomic_store(&warg.stop, false);
    pthread_t wtid;
    assert(pthread_create(&wtid, NULL, mqtt_writer_thread, &warg) == 0);
    xiaotai_delay_ms(50U);
    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    atomic_store(&warg.stop, true);
    pthread_join(wtid, NULL);
    pthread_join(btid, NULL);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);

    assert(atomic_load(&s_tls.uaf_faults) == 0);
    assert(atomic_load(&s_tls.concurrent_ssl_faults) == 0);

    /* 6. P1-3 QoS 1 SEND_NOW pre-reservation, fast PUBACK, full-slot rejection,
     * and wire write-failure slot rollback (outbox_limit_bytes fits only 1 msg). */
    broker.mode = BROKER_NORMAL;
    atomic_store(&broker.pub_received, 0);
    cfg.outbox_limit_bytes = 16U; /* "t/1"+"ok" QoS1 wire len = 11 bytes (fits 1, not 2). */
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));

    /* Oversized QoS 1 SEND_NOW rejected BEFORE sending anything on the wire. */
    int32_t sn_mid = 77;
    assert(xiaotai_mqtt_publish(cli, "t/1", "too-large-payload-20", 20U, 1U,
                                XIAOTAI_MQTT_SEND_NOW, &sn_mid) == XIAOTAI_ERR_NO_MEM);
    assert(sn_mid == 0 && atomic_load(&broker.pub_received) == 0);

    /* Wire write failure MUST roll back the pre-reserved inflight slot & budget! */
    atomic_store(&s_tls.fail_next_ssl_write, true);
    sn_mid = 88;
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U,
                                XIAOTAI_MQTT_SEND_NOW, &sn_mid) == XIAOTAI_FAIL);
    assert(sn_mid == 0 && atomic_load(&broker.pub_received) == 0);

    /* Next QoS 1 SEND_NOW fits in the 16-byte budget (proving rollback freed it),
     * receives fast PUBACK, and frees the inflight slot for a 2nd SEND_NOW! */
    const unsigned sn_int_before = atomic_load(&s_mem_internal_allocs);
    const unsigned sn_bulk_before = atomic_load(&s_mem_bulk_allocs);
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U,
                                XIAOTAI_MQTT_SEND_NOW, &sn_mid) == XIAOTAI_OK && sn_mid > 0);
    assert(atomic_load(&s_mem_internal_allocs) == sn_int_before);
    assert(atomic_load(&s_mem_bulk_allocs) >= sn_bulk_before + 1U);
    assert(xiaotai_signal_take(&obs.published, 2000U));
    assert(obs.pub_mid == sn_mid);

    int32_t sn_mid2 = 0;
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U,
                                XIAOTAI_MQTT_SEND_NOW, &sn_mid2) == XIAOTAI_OK && sn_mid2 > 0);
    assert(xiaotai_signal_take(&obs.published, 2000U));
    assert(obs.pub_mid == sn_mid2 && atomic_load(&broker.pub_received) == 2);

    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    /* 7. Commit 5 P0 regression: 16-bit packet ID wraparound skipping in-flight
     * IDs (0 and 1), delayed/duplicate PUBACK interleaving under io_lock->lock,
     * and write-failure exact-pointer rollback preserving existing inflight nodes. */
    broker.mode = BROKER_MID_WRAP_INTERLEAVE;
    atomic_store(&broker.pub_received, 0);
    cfg.outbox_limit_bytes = 33U; /* Fits 3 x 11-byte QoS1 packets, not 4. */
    assert(pthread_create(&btid, NULL, mqtt_broker_thread, &broker) == 0);
    assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&obs.connected, 2000U));

    /* Packet 1: mid==1 held in-flight (11/33 bytes). */
    int32_t m1 = 0, m_ffff = 0, m_wrap = 0, m_fail = 99, m_flush = 0, m_after = 0;
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m1) == XIAOTAI_OK);
    assert(m1 == 1);

    /* Advance next_msg_id to 0xFFFE: next packet gets 0xFFFF (held in-flight, 22/33 bytes). */
    mqtt_bk_test_set_next_msg_id(cli, 0xFFFEU);
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m_ffff) == XIAOTAI_OK);
    assert(m_ffff == 0xFFFF);

    /* Next packet wraps 0xFFFF -> skip 0 -> skip in-flight 1 -> MUST allocate 2! */
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m_wrap) == XIAOTAI_OK);
    assert(m_wrap == 2);
    assert(xiaotai_signal_take(&obs.published, 2000U));
    assert(obs.pub_mid == 2);

    /* Force wrap check + wire write failure: must skip 0/1, pick 2, and roll back
     * ONLY its own node by pointer without disturbing in-flight mid==1 or 0xFFFF! */
    mqtt_bk_test_set_next_msg_id(cli, 0xFFFFU);
    atomic_store(&s_tls.fail_next_ssl_write, true);
    assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m_fail) == XIAOTAI_FAIL);
    assert(m_fail == 0);

    /* Send "t/f" (fits in remaining 11B -> proves rollback freed failed node's 11B)
     * to flush delayed PUBACK(0xFFFF), PUBACK(1), duplicate late PUBACK(1), and PUBACK(m_flush),
     * while immediately verifying all 4 PUBACKs arrive cleanly with zero UAF! */
    const int pubs_before_flush = atomic_load(&obs.pub_events);
    assert(xiaotai_mqtt_publish(cli, "t/f", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m_flush) == XIAOTAI_OK);
    assert(m_flush != 0 && m_flush != 1 && m_flush != 0xFFFF);
    /* Wait for all 4 PUBACK events (xiaotai_signal_t is binary so count via atomic). */
    while (atomic_load(&obs.pub_events) < pubs_before_flush + 4) {
        assert(xiaotai_signal_take(&obs.published, 2000U));
    }
    while (xiaotai_signal_take(&obs.published, 0U)) {}
    /* All 33 bytes of budget must be free now: 3 fresh back-to-back SEND_NOW succeed! */
    for (int i = 0; i < 3; ++i) {
        m_after = 0;
        assert(xiaotai_mqtt_publish(cli, "t/1", "ok", 2U, 1U, XIAOTAI_MQTT_SEND_NOW, &m_after) == XIAOTAI_OK);
        assert(m_after > 0);
        assert(xiaotai_signal_take(&obs.published, 2000U));
        assert(obs.pub_mid == m_after);
    }
    assert(atomic_load(&s_tls.uaf_faults) == 0);
    assert(atomic_load(&s_tls.concurrent_ssl_faults) == 0);

    assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    pthread_join(btid, NULL);

    xiaotai_signal_deinit(&obs.proto_err);
    xiaotai_signal_deinit(&obs.published);
    xiaotai_signal_deinit(&obs.data_done);
    xiaotai_signal_deinit(&obs.subscribed);
    xiaotai_signal_deinit(&obs.connected);
    close(lfd);
}

/* --------------------------------------------------------------- Clock test */

static void test_lwip_fcntl_nonblock_flags(void)
{
    int fd = lwip_socket(AF_INET, SOCK_DGRAM, 0);
    assert(fd >= 0);

    assert(lwip_fcntl(fd, F_GETFL, 0) == 0);

    /* Reject newlib ARM (0x4000), Linux (0x0800), macOS (0x0004), and arbitrary bits. */
    const int illegal_flags[] = {0x4000, 0x0800, 0x0004, 0x0002, 0x4001};
    for (size_t i = 0U; i < sizeof(illegal_flags) / sizeof(illegal_flags[0]); ++i) {
        errno = 0;
        assert(lwip_fcntl(fd, F_SETFL, illegal_flags[i]) == -1);
        assert(errno == ENOSYS);
    }
    /* Unknown fcntl command must also return -1 / ENOSYS. */
    errno = 0;
    assert(lwip_fcntl(fd, 99, 0) == -1);
    assert(errno == ENOSYS);
    assert(lwip_fcntl(fd, F_GETFL, 0) == 0);

    /* Valid Armino lwIP O_NONBLOCK (1) succeeds and toggles cleanly. */
    assert(O_NONBLOCK == 1);
    assert(lwip_fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
    assert(lwip_fcntl(fd, F_GETFL, 0) == O_NONBLOCK);
    assert(lwip_fcntl(fd, F_SETFL, 0) == 0);
    assert(lwip_fcntl(fd, F_GETFL, 0) == 0);

    lwip_close(fd);
    atomic_store(&s_setfl_enosys_calls, 0);
    atomic_store(&s_setfl_ok_calls, 0);
}

static void test_clock_service(void)
{
    s_tls.rtc_unix_ms = 0;
    const int setfl_ok_before = atomic_load(&s_setfl_ok_calls);
    const char *servers[] = {"127.0.0.1"};
    const xiaotai_clock_config_t ccfg = {
        .servers = servers,
        .server_count = 1U,
        .timezone = "UTC0",
        .probe = false,
        .keep_running = false,
    };
    assert(xiaotai_clock_init(&ccfg) == XIAOTAI_OK);
    const xiaotai_err_t err = xiaotai_clock_sync(40U);
    assert(err == XIAOTAI_ERR_TIMEOUT || err == XIAOTAI_FAIL);
    xiaotai_clock_stats_t cst = {0};
    xiaotai_clock_stats(&cst);
    assert(cst.starts >= 1U);
    /* Wait briefly for background NTP worker to attempt open_ntp_peer() nonblocking setup. */
    for (int i = 0; i < 50 && atomic_load(&s_setfl_ok_calls) == setfl_ok_before; ++i) {
        xiaotai_delay_ms(5U);
    }
    assert(atomic_load(&s_setfl_ok_calls) > setfl_ok_before);
    assert(atomic_load(&s_setfl_enosys_calls) == 0);
    /* bk_ntp_svc task stack MUST use XIAOTAI_MEM_BULK (zero Flash/EasyFlash ops). */
    assert(atomic_load(&s_ntp_task_bulk) >= 1U);
    assert(atomic_load(&s_ntp_task_internal) == 0U);

    /* Direct clock_parallel_probe() with injected F_SETFL failure must fail cleanly. */
    atomic_store(&s_fail_next_setfl, true);
    int64_t sample_ms = 0;
    uint32_t invalid = 0U;
    clock_servers_t probe_svrs = {.count = 1U};
    strncpy(probe_svrs.servers[0], "127.0.0.1", sizeof(probe_svrs.servers[0]) - 1U);
    assert(!clock_parallel_probe(&probe_svrs, &sample_ms, &invalid));
    assert(!atomic_load(&s_fail_next_setfl));

    const int64_t t_2026 = 1767225600000LL;
    assert(xiaotai_clock_set_unix_ms(t_2026) == XIAOTAI_OK);
    assert(xiaotai_clock_synced());
    assert(xiaotai_clock_unix_ms() == t_2026);

    /* Issue #163: newlib _gettimeofday() syscall bridge MUST exist in port/beken/clock.c
     * and forward to bk_rtc_gettimeofday() instead of falling through to libnosys (-1/ENOSYS),
     * preventing uninitialized 0xA5A5A5A5 stack timeval corruption in libTiRTC.a. */
    const int get_before_null = atomic_load(&s_tls.rtc_get_calls);
    errno = 0;
    assert(_gettimeofday(NULL, NULL) == -1);
    assert(errno == EINVAL);
    assert(atomic_load(&s_tls.rtc_get_calls) == get_before_null);

    s_tls.rtc_unix_ms = 1767225600123LL;
    struct timeval tv;
    memset(&tv, 0xA5, sizeof(tv));
    assert(_gettimeofday(&tv, NULL) == 0);
    assert(atomic_load(&s_tls.rtc_get_calls) == get_before_null + 1);
    assert(tv.tv_sec == (time_t)1767225600LL);
    assert(tv.tv_usec == (suseconds_t)123000);

    s_tls.rtc_get_next_err = BK_FAIL;
    errno = 0;
    assert(_gettimeofday(&tv, NULL) == -1);
    assert(errno == EIO);
    assert(atomic_load(&s_tls.rtc_get_calls) == get_before_null + 2);

    clock_bk_test_shutdown();
}

/* ------------------------------------ SMP global-errno & idle-poll regressions */

typedef struct {
    xiaotai_signal_t connected;
    xiaotai_signal_t disconnected;
    xiaotai_signal_t wake;
    xiaotai_signal_t data_done;
    xiaotai_signal_t error_ev;
    atomic_int disconnects;
    atomic_int connects;
    atomic_int wakes;
    atomic_int last_err_detail;
    atomic_int protocol_errors;
    char rx_topic[64];
    uint8_t rx_data[64];
    size_t rx_total;
} smp_mqtt_obs_t;

static void smp_mqtt_handler(void *ctx, const xiaotai_mqtt_event_t *ev)
{
    smp_mqtt_obs_t *o = (smp_mqtt_obs_t *)ctx;
    switch (ev->kind) {
    case XIAOTAI_MQTT_CONNECTED:
        atomic_fetch_add(&o->connects, 1);
        xiaotai_signal_give(&o->connected);
        break;
    case XIAOTAI_MQTT_DISCONNECTED:
        atomic_fetch_add(&o->disconnects, 1);
        xiaotai_signal_give(&o->disconnected);
        break;
    case XIAOTAI_MQTT_WAKE:
        atomic_fetch_add(&o->wakes, 1);
        xiaotai_signal_give(&o->wake);
        break;
    case XIAOTAI_MQTT_ERROR:
        if (ev->error == XIAOTAI_MQTT_ERROR_PROTOCOL) atomic_fetch_add(&o->protocol_errors, 1);
        atomic_store(&o->last_err_detail, (int)ev->detail);
        xiaotai_signal_give(&o->error_ev);
        break;
    case XIAOTAI_MQTT_DATA:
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
    default:
        break;
    }
}

typedef enum {
    SMP_BROKER_IDLE_AND_PUSH = 0,
    SMP_BROKER_SEND_FIN_EOF,
    SMP_BROKER_ACCEPT_PUBLISH,
    SMP_BROKER_EOF_BEFORE_CONNACK,
} smp_broker_mode_t;

typedef struct {
    int lfd;
    smp_broker_mode_t mode;
    xiaotai_signal_t trigger_push;
    xiaotai_signal_t release_close;
    atomic_int pub_received;
    atomic_int ping_received;
    enum { PING_SILENT, PING_PUBLISH, PING_INVALID, PING_VALID } ping_mode;
} smp_broker_t;

static void *smp_mqtt_broker_thread(void *arg)
{
    smp_broker_t *b = (smp_broker_t *)arg;
    int cfd = accept(b->lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    uint8_t h[2], body[256];
    if (recv_exact_fd(cfd, h, 2U) != 0 || h[0] != 0x10U || recv_exact_fd(cfd, body, h[1]) != 0) {
        close(cfd);
        return NULL;
    }
    if (b->mode == SMP_BROKER_EOF_BEFORE_CONNACK) {
        close(cfd);
        return NULL;
    }
    const uint8_t connack[4] = {0x20U, 0x02U, 0x00U, 0x00U};
    (void)send_all_fd(cfd, connack, sizeof(connack));

    if (b->mode == SMP_BROKER_SEND_FIN_EOF) {
        (void)xiaotai_signal_take(&b->trigger_push, 2000U);
        (void)shutdown(cfd, SHUT_WR);
        (void)xiaotai_signal_take(&b->release_close, 2000U);
        close(cfd);
        return NULL;
    }

    if (b->mode == SMP_BROKER_ACCEPT_PUBLISH) {
        while (recv_exact_fd(cfd, h, 2U) == 0) {
            const uint8_t ptype = (uint8_t)(h[0] >> 4);
            const size_t rlen = h[1];
            if (rlen > 0U && recv_exact_fd(cfd, body, rlen) != 0) break;
            if (ptype == 12U) {
                assert(h[0] == 0xC0U && rlen == 0U);
                atomic_fetch_add(&b->ping_received, 1);
                if (b->ping_mode == PING_VALID || b->ping_mode == PING_INVALID) {
                    const uint8_t resp[] = {b->ping_mode == PING_VALID ? 0xD0U : 0xD1U, 0x00U};
                    assert(send_all_fd(cfd, resp, sizeof(resp)));
                } else if (b->ping_mode == PING_PUBLISH) {
                    const uint8_t pub[] = {0x30U, 0x04U, 0x00U, 0x01U, 't', 'x'};
                    assert(send_all_fd(cfd, pub, sizeof(pub)));
                }
            }
            if (ptype == 3U) {
                atomic_fetch_add(&b->pub_received, 1);
                if (((h[0] >> 1) & 3U) == 1U) {
                    const size_t tlen = ((size_t)body[0] << 8) | body[1];
                    const uint8_t puback[4] = {0x40U, 0x02U, body[2U + tlen], body[3U + tlen]};
                    (void)send_all_fd(cfd, puback, sizeof(puback));
                }
            }
        }
        close(cfd);
        return NULL;
    }

    /* SMP_BROKER_IDLE_AND_PUSH: stay idle (receiving any client packets) until
     * trigger_push fires, then push a QoS0 PUBLISH and keep draining client packets. */
    bool pushed = false;
    for (;;) {
        if (!pushed && xiaotai_signal_take(&b->trigger_push, 0U)) {
            const uint8_t pub[] = {0x30U, 0x09U, 0x00U, 0x03U, 's', '/', '1', 'p', 'o', 'n', 'g'};
            (void)send_all_fd(cfd, pub, sizeof(pub));
            pushed = true;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(cfd, &rfds);
        struct timeval tv = {.tv_sec = 0, .tv_usec = 10000};
        const int r = select(cfd + 1, &rfds, NULL, NULL, &tv);
        if (r < 0) break;
        if (r == 0) continue;
        if (recv_exact_fd(cfd, h, 2U) != 0) break;
        const size_t rlen = h[1];
        if (rlen > 0U && recv_exact_fd(cfd, body, rlen) != 0) break;
        if ((h[0] >> 4) == 3U) atomic_fetch_add(&b->pub_received, 1);
    }
    close(cfd);
    return NULL;
}

/* #820: scale the 60 s keepalive and 30 s application heartbeat by 1/60.
 * Keep TCP open across each probe until the client itself disconnects. */
static void test_mqtt_keepalive(void)
{
    sock_fault_reset();
    uint16_t port = 0U;
    int lfd = make_listener(&port);
    char uri[64];
    snprintf(uri, sizeof(uri), "mqtt://127.0.0.1:%u", (unsigned)port);
    smp_mqtt_obs_t obs = {0};
    assert(xiaotai_signal_init(&obs.connected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.disconnected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.data_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.error_ev) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.wake) == XIAOTAI_OK);
    const xiaotai_mqtt_config_t cfg = {
        .uri = uri, .client_id = "xt_ping", .keepalive_s = 1U,
        .handler = smp_mqtt_handler, .ctx = &obs,
    };
    xiaotai_mqtt_t *cli = NULL;
    assert(xiaotai_mqtt_create(&cfg, &cli) == XIAOTAI_OK);
    assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);

    /* Each failure must reconnect before the next broker can send CONNACK. */
    for (int session = PING_SILENT; session <= PING_VALID; ++session) {
        smp_broker_t broker = {
            .lfd = lfd, .mode = SMP_BROKER_ACCEPT_PUBLISH, .ping_mode = session,
        };
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_mqtt_broker_thread, &broker) == 0);
        assert(xiaotai_signal_take(&obs.connected, 2000U));
        bool disconnected = false;
        for (int tick = 0; tick < 5; ++tick) {
            const xiaotai_err_t rc = xiaotai_mqtt_publish(cli, "hb", "x", 1U, 0U,
                                                          XIAOTAI_MQTT_SEND_QUEUED, NULL);
            /* The heartbeat can race socket teardown before the callback. */
            if (session != PING_VALID && rc == XIAOTAI_ERR_INVALID_STATE) {
                assert(xiaotai_signal_take(&obs.disconnected, 2000U));
                disconnected = true;
                break;
            }
            assert(rc == XIAOTAI_OK);
            if (xiaotai_signal_take(&obs.disconnected, 500U)) {
                disconnected = true;
                break;
            }
        }
        if (session == PING_VALID) {
            assert(!disconnected);
            assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        } else {
            assert(disconnected);
        }
        assert(pthread_join(tid, NULL) == 0);
        assert(atomic_load(&broker.pub_received) >= (session == PING_INVALID ? 2 : 3));
        assert(atomic_load(&obs.protocol_errors) == (session >= PING_INVALID ? 1 : 0));
        if (session == PING_VALID) {
            assert(atomic_load(&broker.ping_received) >= 2);
            assert(atomic_load(&obs.connects) == 4 && atomic_load(&obs.disconnects) == 3);
        } else {
            assert(atomic_load(&broker.ping_received) == 1);
            if (session == PING_PUBLISH) assert(xiaotai_signal_take(&obs.data_done, 0U));
            if (session == PING_INVALID) assert(xiaotai_signal_take(&obs.error_ev, 0U));
        }
    }
    assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
    xiaotai_signal_deinit(&obs.wake);
    xiaotai_signal_deinit(&obs.error_ev);
    xiaotai_signal_deinit(&obs.data_done);
    xiaotai_signal_deinit(&obs.disconnected);
    xiaotai_signal_deinit(&obs.connected);
    close(lfd);
}

static void test_mqtt_smp_errno_and_idle(void)
{
    static const char kTestCa[] = "-----BEGIN CERTIFICATE-----\nTESTCA\n-----END CERTIFICATE-----\n";
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);

    uint16_t port = 0U;
    int lfd = make_listener(&port);

    smp_mqtt_obs_t obs = {0};
    assert(xiaotai_signal_init(&obs.connected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.disconnected) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.wake) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.data_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&obs.error_ev) == XIAOTAI_OK);

    const xiaotai_mqtt_create_options_t opts_no_reconn = {
        .struct_size = sizeof(opts_no_reconn),
        .reconnect = XIAOTAI_MQTT_RECONNECT_DISABLED,
    };

    /* 1. Idle MQTT (both plain mqtt:// and TLS mqtts://): select() timeout MUST NOT
     * trigger empty 50 Hz lwip_recv() calls; wake, queued publish, and TLS buffered
     * packets MUST still be delivered promptly. */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        atomic_store(&obs.disconnects, 0);
        atomic_store(&obs.wakes, 0);
        while (xiaotai_signal_take(&obs.connected, 0U)) {}
        while (xiaotai_signal_take(&obs.disconnected, 0U)) {}
        while (xiaotai_signal_take(&obs.wake, 0U)) {}
        while (xiaotai_signal_take(&obs.data_done, 0U)) {}

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_IDLE_AND_PUSH};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "%s://127.0.0.1:%u", use_tls ? "mqtts" : "mqtt", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_idle",
            .keepalive_s = 30U,
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        /* Also test non-blocking connect() returning -1 with clobbered errno == 0 + SO_ERROR == 0! */
        atomic_store(&s_sock_fault.connect_clobber_errno, 0);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.connected, 2000U));

        /* Stay completely idle for 150 ms (>7 x 20 ms poll slices): 0 extra lwip_recv() calls! */
        xiaotai_delay_ms(30U);
        const int recv_idle_start = atomic_load(&s_sock_fault.recv_calls);
        xiaotai_delay_ms(150U);
        const int recv_idle_end = atomic_load(&s_sock_fault.recv_calls);
        assert(recv_idle_end == recv_idle_start);
        assert(atomic_load(&obs.disconnects) == 0);

        /* Wake and queued publish are not starved by select(). */
        assert(xiaotai_mqtt_wake(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.wake, 500U));
        assert(xiaotai_mqtt_publish(cli, "q/1", "hi", 2U, 0U, XIAOTAI_MQTT_SEND_QUEUED, NULL) == XIAOTAI_OK);
        for (int i = 0; i < 50 && atomic_load(&broker.pub_received) == 0; ++i) xiaotai_delay_ms(10U);
        assert(atomic_load(&broker.pub_received) == 1);

        /* TLS buffered bytes (mbedtls_ssl_get_bytes_avail > 0 AND mbedtls_ssl_check_pending != 0)
         * MUST drain without socket readability! */
        if (use_tls) {
            const uint8_t buffered_pub[] = {0x30U, 0x08U, 0x00U, 0x03U, 't', '/', 'b', 'b', 'u', 'f'};
            atomic_store(&s_tls.check_pending_only, false);
            memcpy(s_tls.pending_rx, buffered_pub, sizeof(buffered_pub));
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_len, sizeof(buffered_pub), memory_order_release);
            assert(xiaotai_signal_take(&obs.data_done, 1000U));
            assert(strcmp(obs.rx_topic, "t/b") == 0 && obs.rx_total == 3U && memcmp(obs.rx_data, "buf", 3U) == 0);
            /* Reset len BEFORE pos so background owner task can never observe plen > ppos! */
            atomic_store_explicit(&s_tls.pending_rx_len, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);

            /* Also verify mbedtls_ssl_check_pending() != 0 drains when bytes_avail() == 0! */
            const uint8_t pending_pub[] = {0x30U, 0x08U, 0x00U, 0x03U, 't', '/', 'p', 'p', 'n', 'd'};
            atomic_store(&s_tls.check_pending_only, true);
            memcpy(s_tls.pending_rx, pending_pub, sizeof(pending_pub));
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_len, sizeof(pending_pub), memory_order_release);
            assert(xiaotai_signal_take(&obs.data_done, 1000U));
            assert(strcmp(obs.rx_topic, "t/p") == 0 && obs.rx_total == 3U && memcmp(obs.rx_data, "pnd", 3U) == 0);
            atomic_store_explicit(&s_tls.pending_rx_len, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);
            atomic_store(&s_tls.check_pending_only, false);
        }

        /* 2. Inject lwip_recv() == -1 with errno clobbered to 0 (then ENOMEM) while SO_ERROR == 0,
         * then trigger a real inbound PUBLISH -> MUST tolerate clobbered errno and receive PUBLISH! */
        atomic_store(&s_sock_fault.recv_inject_errno, 0);
        atomic_store(&s_sock_fault.recv_inject_count, 3);
        xiaotai_signal_give(&broker.trigger_push);
        assert(xiaotai_signal_take(&obs.data_done, 2000U));
        assert(strcmp(obs.rx_topic, "s/1") == 0 && obs.rx_total == 4U && memcmp(obs.rx_data, "pong", 4U) == 0);
        assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);
        assert(atomic_load(&obs.disconnects) == 0);

        /* 3. Inject lwip_send() == -1 with errno clobbered to 0 while SO_ERROR == 0 -> retries & succeeds! */
        atomic_store(&s_sock_fault.send_inject_errno, 0);
        atomic_store(&s_sock_fault.send_inject_count, 2);
        assert(xiaotai_mqtt_publish(cli, "s/tx", "ok", 2U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_OK);
        assert(atomic_load(&s_sock_fault.send_inject_count) == 0);
        assert(atomic_load(&obs.disconnects) == 0);

        /* 4. Inject lwip_send() == -1 with errno clobbered to ENOMEM while SO_ERROR == 0 -> retries & succeeds! */
        atomic_store(&s_sock_fault.send_inject_errno, ENOMEM);
        atomic_store(&s_sock_fault.send_inject_count, 1);
        assert(xiaotai_mqtt_publish(cli, "s/tx2", "ok", 2U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_OK);
        assert(atomic_load(&s_sock_fault.send_inject_count) == 0);

        /* 4b. P1-1: Transient >= 25 ms send EAGAIN / ENOMEM (simulating H.264 IDR pbuf
         * exhaustion while select(wfds) stays immediately ready) MUST recover via bounded
         * backoff without dropping the healthy connection! */
        const int transient_errs[2] = {EAGAIN, ENOMEM};
        for (size_t te = 0U; te < 2U; ++te) {
            atomic_store(&s_sock_fault.send_inject_errno, transient_errs[te]);
            atomic_store(&s_sock_fault.send_inject_until_us, (long long)xiaotai_time_us() + 25000LL);
            assert(xiaotai_mqtt_publish(cli, "s/idr", "ok", 2U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_OK);
            atomic_store(&s_sock_fault.send_inject_until_us, 0LL);
            assert(atomic_load(&obs.disconnects) == 0);
        }

        /* 4c. P1-2: lwip_send() with SO_ERROR == 0 (valid fd, connected peer) and cross-core
         * clobbered errno == EBADF / EINVAL MUST be tolerated after getsockopt(SO_ERROR)! */
        const int send_clobber_errs[2] = {EBADF, EINVAL};
        for (size_t sc = 0U; sc < 2U; ++sc) {
            atomic_store(&s_sock_fault.send_inject_errno, send_clobber_errs[sc]);
            atomic_store(&s_sock_fault.send_inject_count, 2);
            assert(xiaotai_mqtt_publish(cli, "s/clb", "ok", 2U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_OK);
            assert(atomic_load(&s_sock_fault.send_inject_count) == 0);
            assert(atomic_load(&obs.disconnects) == 0);
        }

        /* 5. Persistent lwip_send() == -1 with errno == 0 & SO_ERROR == 0 -> bounded retry fails cleanly (no hang)! */
        atomic_store(&s_sock_fault.send_inject_errno, 0);
        atomic_store(&s_sock_fault.send_inject_count, 100);
        assert(xiaotai_mqtt_publish(cli, "s/fail", "no", 2U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_FAIL);
        sock_fault_reset();

        /* 5b. P1-1: lwip_send() == -1 with EHOSTUNREACH (ERR_RTE) MUST fail on the FIRST call
         * without retrying (retrying would duplicate payload into lwIP pcb->unsent!). */
        const int send_before_rte = atomic_load(&s_sock_fault.send_calls);
        atomic_store(&s_sock_fault.send_inject_errno, EHOSTUNREACH);
        atomic_store(&s_sock_fault.send_inject_count, 5);
        assert(xiaotai_mqtt_publish(cli, "s/rte", "x", 1U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_FAIL);
        assert(atomic_load(&s_sock_fault.send_calls) == send_before_rte + 1);
        sock_fault_reset();

        /* 5c. P1-1: Persistent lwip_send() == -1 with errno clobbered to EAGAIN while sendevent==1
         * MUST trip bounded retry quickly (< 500 ms) via backoff (>= 40 ms, not 0 ms tight spin)! */
        const int64_t t_eagain_start = xiaotai_time_us();
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_count, 100);
        assert(xiaotai_mqtt_publish(cli, "s/spin", "x", 1U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_FAIL);
        const int64_t eagain_dt = xiaotai_time_us() - t_eagain_start;
        assert(eagain_dt >= 40000LL && eagain_dt < 500000LL);
        sock_fault_reset();

        /* 5d. P1-1: lwip_send() == -1 with ENOTCONN (pcb==NULL, SO_ERROR==0, errevent==0) even if
         * errno clobbered to EAGAIN -> getpeername() fails -> fails on FIRST call! */
        const int send_before_enotconn = atomic_load(&s_sock_fault.send_calls);
        atomic_store(&s_sock_fault.peername_force_enotconn, true);
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_count, 5);
        assert(xiaotai_mqtt_publish(cli, "s/nc", "x", 1U, 0U, XIAOTAI_MQTT_SEND_NOW, NULL) == XIAOTAI_FAIL);
        assert(atomic_load(&s_sock_fault.send_calls) == send_before_enotconn + 1);
        sock_fault_reset();

        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    /* 6. lwip_recv() == -1 with unrelated clobbered errno (ENOMEM) & SO_ERROR == 0 stays connected! */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        atomic_store(&obs.disconnects, 0);
        while (xiaotai_signal_take(&obs.connected, 0U)) {}
        while (xiaotai_signal_take(&obs.disconnected, 0U)) {}
        while (xiaotai_signal_take(&obs.data_done, 0U)) {}

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_IDLE_AND_PUSH};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "%s://127.0.0.1:%u", use_tls ? "mqtts" : "mqtt", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_rst",
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.connected, 2000U));

        /* Unrelated clobbered errno (ENOMEM) with SO_ERROR == 0 -> tolerated, packet arrives! */
        atomic_store(&s_sock_fault.recv_inject_errno, ENOMEM);
        atomic_store(&s_sock_fault.recv_inject_count, 2);
        xiaotai_signal_give(&broker.trigger_push);
        assert(xiaotai_signal_take(&obs.data_done, 2000U));
        assert(atomic_load(&obs.disconnects) == 0);

        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    /* 6b. Verify real SO_ERROR == ECONNRESET during recv triggers DISCONNECTED immediately. */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        atomic_store(&obs.disconnects, 0);
        while (xiaotai_signal_take(&obs.connected, 0U)) {}
        while (xiaotai_signal_take(&obs.disconnected, 0U)) {}

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_ACCEPT_PUBLISH};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "%s://127.0.0.1:%u", use_tls ? "mqtts" : "mqtt", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_rst2",
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.connected, 2000U));

        /* Arm recv fault with errno == 0 and SO_ERROR == ECONNRESET, then send QoS1 so PUBACK wakes select(). */
        /* Arm SO_ERROR == ECONNRESET at recv() time (not during connect())! */
        atomic_store(&s_sock_fault.recv_inject_so_error, ECONNRESET);
        atomic_store(&s_sock_fault.recv_inject_errno, 0);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        int32_t mid = 0;
        assert(xiaotai_mqtt_publish(cli, "r/1", "x", 1U, 1U, XIAOTAI_MQTT_SEND_NOW, &mid) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.disconnected, 2000U));
        assert(atomic_load(&obs.disconnects) == 1);

        sock_fault_reset();
        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    /* 6c. P1-3: Mirror BK-AVDK err_tcp() setting BOTH rfds AND efds while pending_err was
     * already consumed (SO_ERROR == 0), covering BOTH saved_err==0 and saved_err==EAGAIN paths
     * through lwip_recv() -> bk_sock_is_would_block() -> bk_sock_has_except_error()! */
    for (int clobber_case = 0; clobber_case < 2; ++clobber_case) {
        sock_fault_reset();
        atomic_store(&obs.disconnects, 0);
        while (xiaotai_signal_take(&obs.connected, 0U)) {}
        while (xiaotai_signal_take(&obs.disconnected, 0U)) {}

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_IDLE_AND_PUSH};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "mqtt://127.0.0.1:%u", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_except",
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.connected, 2000U));

        /* Arm lwip_recv() -> -1 with errno=0 (case 0) or errno=EAGAIN (case 1), SO_ERROR=0,
         * and select() reporting BOTH rfds AND efds (so bk_sock_wait_ready returns 1 and
         * handle_inbound_packet enters lwip_recv() -> bk_sock_is_would_block()!). */
        const int recv_before_rst = atomic_load(&s_sock_fault.recv_calls);
        atomic_store(&s_sock_fault.so_error_override, 0);
        atomic_store(&s_sock_fault.recv_inject_errno, clobber_case == 0 ? 0 : EAGAIN);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        atomic_store(&s_sock_fault.select_force_rw_except, true);
        assert(xiaotai_signal_take(&obs.disconnected, 2000U));
        assert(atomic_load(&obs.disconnects) == 1);
        assert(atomic_load(&s_sock_fault.recv_calls) > recv_before_rst);

        sock_fault_reset();
        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    /* 7. Peer FIN EOF (lwip_recv() == 0) with SO_ERROR == 0 AND errno == EAGAIN ->
     * MUST disconnect immediately (never spin as EAGAIN)! */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        atomic_store(&obs.disconnects, 0);
        while (xiaotai_signal_take(&obs.connected, 0U)) {}
        while (xiaotai_signal_take(&obs.disconnected, 0U)) {}

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_SEND_FIN_EOF};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "%s://127.0.0.1:%u", use_tls ? "mqtts" : "mqtt", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_eof",
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.connected, 2000U));

        atomic_store(&s_sock_fault.eof_clobber_errno, EAGAIN);
        xiaotai_signal_give(&broker.trigger_push);
        assert(xiaotai_signal_take(&obs.disconnected, 2000U));
        assert(atomic_load(&obs.disconnects) == 1);

        xiaotai_signal_give(&broker.release_close);
        sock_fault_reset();
        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    /* 8. P1-2: lwip_recv() with SO_ERROR == 0 & global errno clobbered to EHOSTUNREACH /
     * EBADF / EINVAL / EPIPE MUST NOT disconnect healthy MQTT/MQTTS links, AND connect()
     * in SYN_SENT must survive even a foreign route error. */
    {
        const int recv_clobbers[4] = {EHOSTUNREACH, EBADF, EINVAL, EPIPE};
        const int conn_clobbers[] = {EBADF, EINVAL, EPIPE, EHOSTUNREACH};
        for (size_t idx = 0U; idx < 4U; ++idx) {
            sock_fault_reset();
            atomic_store(&obs.disconnects, 0);
            while (xiaotai_signal_take(&obs.connected, 0U)) {}
            while (xiaotai_signal_take(&obs.disconnected, 0U)) {}
            while (xiaotai_signal_take(&obs.data_done, 0U)) {}

            smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_IDLE_AND_PUSH};
            assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
            assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
            pthread_t btid;
            assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

            char uri[64];
            snprintf(uri, sizeof(uri), "%s://127.0.0.1:%u",
                     (idx & 1U) ? "mqtts" : "mqtt", (unsigned)port);
            const xiaotai_mqtt_config_t cfg = {
                .uri = uri,
                .client_id = "xt_smp_p12",
                .handler = smp_mqtt_handler,
                .ctx = &obs,
            };
            xiaotai_mqtt_t *cli = NULL;
            assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
            atomic_store(&s_sock_fault.connect_clobber_errno, conn_clobbers[idx]);
            assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
            assert(xiaotai_signal_take(&obs.connected, 2000U));

            atomic_store(&s_sock_fault.recv_inject_errno, recv_clobbers[idx]);
            atomic_store(&s_sock_fault.recv_inject_count, 2);
            xiaotai_signal_give(&broker.trigger_push);
            assert(xiaotai_signal_take(&obs.data_done, 2000U));
            assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);
            assert(atomic_load(&obs.disconnects) == 0);

            sock_fault_reset();
            assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
            assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
            pthread_join(btid, NULL);
            xiaotai_signal_deinit(&broker.trigger_push);
            xiaotai_signal_deinit(&broker.release_close);
        }
    }

    /* 9. P2-3: mqtt_read_exact_locked() EOF during CONNACK MUST set last_sock_err = ECONNRESET
     * instead of falling back to clobbered global errno (e.g. 0)! */
    {
        sock_fault_reset();
        while (xiaotai_signal_take(&obs.error_ev, 0U)) {}
        atomic_store(&obs.last_err_detail, 0);
        atomic_store(&s_sock_fault.eof_clobber_errno, 0);

        smp_broker_t broker = {.lfd = lfd, .mode = SMP_BROKER_EOF_BEFORE_CONNACK};
        assert(xiaotai_signal_init(&broker.trigger_push) == XIAOTAI_OK);
        assert(xiaotai_signal_init(&broker.release_close) == XIAOTAI_OK);
        pthread_t btid;
        assert(pthread_create(&btid, NULL, smp_mqtt_broker_thread, &broker) == 0);

        char uri[64];
        snprintf(uri, sizeof(uri), "mqtt://127.0.0.1:%u", (unsigned)port);
        const xiaotai_mqtt_config_t cfg = {
            .uri = uri,
            .client_id = "xt_smp_connack_eof",
            .handler = smp_mqtt_handler,
            .ctx = &obs,
        };
        xiaotai_mqtt_t *cli = NULL;
        assert(xiaotai_mqtt_create_with_options(&cfg, &opts_no_reconn, &cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_start(cli) == XIAOTAI_OK);
        assert(xiaotai_signal_take(&obs.error_ev, 2000U));
        assert(atomic_load(&obs.last_err_detail) == ECONNRESET);

        sock_fault_reset();
        assert(xiaotai_mqtt_stop(cli) == XIAOTAI_OK);
        assert(xiaotai_mqtt_destroy(cli) == XIAOTAI_OK);
        pthread_join(btid, NULL);
        xiaotai_signal_deinit(&broker.trigger_push);
        xiaotai_signal_deinit(&broker.release_close);
    }

    xiaotai_signal_deinit(&obs.error_ev);
    xiaotai_signal_deinit(&obs.data_done);
    xiaotai_signal_deinit(&obs.wake);
    xiaotai_signal_deinit(&obs.disconnected);
    xiaotai_signal_deinit(&obs.connected);
    close(lfd);
    sock_fault_reset();
}

static void *smp_http_keepalive_server(void *arg)
{
    int lfd = *(int *)arg;
    int cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    for (int i = 0; i < 2; ++i) {
        char req[512];
        ssize_t n = recv(cfd, req, sizeof(req), 0);
        if (n <= 0) break;
        const char *resp = (i == 0)
            ? "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: keep-alive\r\n\r\nping"
            : "HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\npong";
        if (!send_all_fd(cfd, resp, strlen(resp))) break;
    }
    close(cfd);
    return NULL;
}

static void *smp_http_eof_server(void *arg)
{
    int lfd = *(int *)arg;
    int cfd = accept(lfd, NULL, NULL);
    if (cfd < 0) return NULL;
    char req[512];
    (void)recv(cfd, req, sizeof(req), 0);
    const char *resp = "HTTP/1.1 200 OK\r\nContent-Length: 10\r\nConnection: close\r\n\r\nabcd";
    (void)send_all_fd(cfd, resp, strlen(resp));
    close(cfd);
    return NULL;
}

static void test_http_smp_errno(void)
{
    static const char kTestCa[] = "-----BEGIN CERTIFICATE-----\nTESTCA\n-----END CERTIFICATE-----\n";
    assert(xiaotai_bk_tls_set_ca_pem(kTestCa, sizeof(kTestCa)) == XIAOTAI_OK);

    uint16_t port = 0U;
    int lfd = make_listener(&port);
    xiaotai_http_t *cli = NULL;
    assert(xiaotai_http_create(NULL, &cli) == XIAOTAI_OK && cli != NULL);

    /* A foreign route error cannot invalidate an active handshake. Normal
     * nonblocking connect/send/recv must not emit any socket diagnostics. */
    for (int i = 0; i < 2; ++i) {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
        char url[80];
        snprintf(url, sizeof(url), "%s://127.0.0.1:%u/private", i ? "https" : "http", (unsigned)port);
        const xiaotai_http_request_t req = {.method = XIAOTAI_HTTP_GET, .url = url, .timeout_ms = 2000U};
        uint8_t body[32];
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.connect_clobber_errno, i ? EINPROGRESS : EHOSTUNREACH);
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_count, 1);
        atomic_store(&s_sock_fault.recv_inject_errno, EWOULDBLOCK);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
        assert(s_sock_warnings == 0U);
        pthread_join(tid, NULL);
    }
    {
        sock_fault_reset();
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET, .url = "https://resolve.invalid/private", .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {0};
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == EAI_MEMORY);
        assert(s_sock_warnings == 0U);
    }

    /* 1. HTTP & HTTPS: connect() clobbered errno == 0, send() clobbered errno == 0/ENOMEM,
     * recv() clobbered errno == 0/ENOMEM while SO_ERROR == 0, plus keep-alive reuse! */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);

        char url[64];
        snprintf(url, sizeof(url), "%s://127.0.0.1:%u/ok", use_tls ? "https" : "http", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
            .keep_alive = true,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};

        atomic_store(&s_sock_fault.connect_clobber_errno, 0);
        atomic_store(&s_sock_fault.send_inject_errno, 0);
        atomic_store(&s_sock_fault.send_inject_count, 2);
        atomic_store(&s_sock_fault.recv_inject_errno, 0);
        atomic_store(&s_sock_fault.recv_inject_count, 2);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
        assert(resp.status == 200 && resp.size == 4U && memcmp(body, "ping", 4U) == 0);
        assert(resp.kept);
        assert(atomic_load(&s_sock_fault.send_inject_count) == 0);
        assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);

        /* Second request reuses keep-alive connection with unrelated clobbered errno (ENOMEM). */
        const int recv_before_idle = atomic_load(&s_sock_fault.recv_calls);
        assert(xiaotai_http_idle_connection(cli));
        assert(atomic_load(&s_sock_fault.recv_calls) == recv_before_idle); /* select()==0 avoids lwip_recv */

        memset(body, 0, sizeof(body));
        resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.send_inject_errno, ENOMEM);
        atomic_store(&s_sock_fault.send_inject_count, 1);
        atomic_store(&s_sock_fault.recv_inject_errno, ENOMEM);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
        assert(resp.reused && resp.status == 200 && resp.size == 4U && memcmp(body, "pong", 4U) == 0);
        assert(s_sock_warnings == 0U);

        pthread_join(tid, NULL);
    }

    /* 2. SO_ERROR == ECONNRESET wins over a clobbered 0 or EAGAIN. */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "%s://127.0.0.1:%u/rst", use_tls ? "https" : "http", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        /* Arm SO_ERROR == ECONNRESET at recv() time (not during connect())! */
        atomic_store(&s_sock_fault.recv_inject_so_error, ECONNRESET);
        atomic_store(&s_sock_fault.recv_inject_errno, use_tls ? EAGAIN : 0);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == ECONNRESET);
        assert(atomic_load(&s_sock_fault.so_error_reads) == 1);
        expect_socket_warning("recv", ECONNRESET, "fd");
        pthread_join(tid, NULL);
    }

    /* 3. HTTP & HTTPS recv() == 0 (peer FIN EOF on truncated body) with errno == EAGAIN & SO_ERROR == 0 ->
     * MUST fail immediately as BODY_TRUNCATED (never loop as EAGAIN)! */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "%s://127.0.0.1:%u/eof", use_tls ? "https" : "http", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.eof_clobber_errno, EAGAIN);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.receive_fault == XIAOTAI_HTTP_RECEIVE_FAULT_BODY_TRUNCATED);
        pthread_join(tid, NULL);
    }

    /* 4. Persistent HTTP send() == -1 with errno == 0 & SO_ERROR == 0 -> bounded retry fails cleanly! */
    {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/sendfail", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 500U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.send_inject_errno, 0);
        atomic_store(&s_sock_fault.send_inject_count, 100);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        sock_fault_reset();
        pthread_join(tid, NULL);
    }

    /* 5. P1-1: HTTP send() == -1 with EHOSTUNREACH (ERR_RTE) MUST fail on FIRST attempt
     * (never duplicate writes into lwIP pcb->unsent) and report EHOSTUNREACH! */
    {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/rte", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        const int send_before = atomic_load(&s_sock_fault.send_calls);
        atomic_store(&s_sock_fault.send_inject_errno, EHOSTUNREACH);
        atomic_store(&s_sock_fault.send_inject_count, 5);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == EHOSTUNREACH);
        expect_socket_warning("send", EHOSTUNREACH, "hint");
        assert(atomic_load(&s_sock_fault.send_calls) == send_before + 1);
        sock_fault_reset();
        pthread_join(tid, NULL);
    }

    /* 6. P1-1: HTTP/HTTPS send() transient >= 25 ms EAGAIN / ENOMEM while select(wfds)
     * stays immediately ready MUST recover via bounded backoff, while persistent EAGAIN
     * MUST trip circuit breaker in >= 40 ms and < 500 ms (no 0 ms tight spin, no 2000 ms hang)! */
    for (int use_tls = 0; use_tls <= 1; ++use_tls) {
        const int transient_errs[2] = {EAGAIN, ENOMEM};
        for (size_t te = 0U; te < 2U; ++te) {
            sock_fault_reset();
            pthread_t tid;
            assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
            char url[64];
            snprintf(url, sizeof(url), "%s://127.0.0.1:%u/idr_tx",
                     use_tls ? "https" : "http", (unsigned)port);
            uint8_t body[32] = {0};
            const xiaotai_http_request_t req = {
                .method = XIAOTAI_HTTP_GET,
                .url = url,
                .timeout_ms = 2000U,
            };
            xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
            atomic_store(&s_sock_fault.send_inject_errno, transient_errs[te]);
            atomic_store(&s_sock_fault.send_inject_until_us, (long long)xiaotai_time_us() + 25000LL);
            assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
            assert(resp.status == 200 && resp.size == 4U && memcmp(body, "ping", 4U) == 0);
            sock_fault_reset();
            pthread_join(tid, NULL);
        }
    }
    {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/eagainspin", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        const int64_t t0 = xiaotai_time_us();
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_count, 100);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        const int64_t dt = xiaotai_time_us() - t0;
        assert(dt >= 40000LL && dt < 500000LL);
        assert(s_sock_warnings == 0U);
        sock_fault_reset();
        pthread_join(tid, NULL);
    }

    /* 6b. P1-2: HTTP/HTTPS lwip_recv() with SO_ERROR == 0 and global errno clobbered to
     * EHOSTUNREACH / EBADF / EINVAL / EPIPE, plus lwip_connect() SYN_SENT with errno
     * clobbered to EBADF / EINVAL / EPIPE, and lwip_send() with errno clobbered to
     * codes outside the SDK TCP error table must survive without false disconnects. */
    {
        const int recv_clobbers[4] = {EHOSTUNREACH, EBADF, EINVAL, EPIPE};
        const int conn_clobbers[3] = {EBADF, EINVAL, EPIPE};
        const int send_clobbers[] = {EBADF, EINVAL, EPIPE, ENETUNREACH};
        for (size_t idx = 0U; idx < 4U; ++idx) {
            sock_fault_reset();
            pthread_t tid;
            assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
            char url[64];
            snprintf(url, sizeof(url), "%s://127.0.0.1:%u/p12",
                     (idx & 1U) ? "https" : "http", (unsigned)port);
            uint8_t body[32] = {0};
            const xiaotai_http_request_t req = {
                .method = XIAOTAI_HTTP_GET,
                .url = url,
                .timeout_ms = 2000U,
            };
            xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
            atomic_store(&s_sock_fault.connect_clobber_errno, conn_clobbers[idx % 3U]);
            atomic_store(&s_sock_fault.send_inject_errno, send_clobbers[idx]);
            atomic_store(&s_sock_fault.send_inject_count, 2);
            atomic_store(&s_sock_fault.recv_inject_errno, recv_clobbers[idx]);
            atomic_store(&s_sock_fault.recv_inject_count, 2);
            assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
            assert(resp.status == 200 && resp.size == 4U && memcmp(body, "ping", 4U) == 0);
            assert(atomic_load(&s_sock_fault.send_inject_count) == 0);
            assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);
            sock_fault_reset();
            pthread_join(tid, NULL);
        }
    }

    /* 6c. P2-1: bk_sock_wait_ready() consuming non-zero SO_ERROR on select() EINTR MUST
     * propagate the exact SO_ERROR (e.g. ECONNABORTED) to platform_error instead of losing it! */
    {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_eof_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/eintr_soerr", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        /* Trigger one EAGAIN on send() to enter wait_socket_io() -> bk_sock_wait_ready(),
         * then inject select() == -1 / EINTR with consume-on-read SO_ERROR == ECONNABORTED! */
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_eintr_so_error, ECONNABORTED);
        atomic_store(&s_sock_fault.send_inject_count, 1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == ECONNABORTED);
        assert(atomic_load(&s_sock_fault.so_error_reads) == 1);
        expect_socket_warning("wait_tx", ECONNABORTED, "fd");
        assert(atomic_load(&s_sock_fault.select_eintr_count) == 0);
        sock_fault_reset();
        pthread_join(tid, NULL);

        /* And verify select() == -1 / EINTR with SO_ERROR == 0 retries cleanly! */
        assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
        resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.send_inject_errno, EAGAIN);
        atomic_store(&s_sock_fault.send_inject_eintr_so_error, 0);
        atomic_store(&s_sock_fault.send_inject_count, 1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK);
        assert(resp.status == 200 && resp.size == 4U && memcmp(body, "ping", 4U) == 0);
        assert(atomic_load(&s_sock_fault.select_eintr_count) == 0);
        sock_fault_reset();
        pthread_join(tid, NULL);
    }

    /* 7. P1-2: Non-blocking connect() real ECONNREFUSED (closed port) MUST fail immediately
     * with ECONNREFUSED, and synchronous connect() failure (unconnected PCB + errno clobbered
     * to 0 or EAGAIN) MUST fail immediately (< 300 ms, NOT 2000 ms timeout)! */
    {
        sock_fault_reset();
        uint16_t dead_port = 0U;
        int dead_lfd = make_listener(&dead_port);
        close(dead_lfd); /* Unbound/closed port -> ECONNREFUSED */

        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/refused", (unsigned)dead_port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        const int64_t t0 = xiaotai_time_us();
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == ECONNREFUSED);
        expect_socket_warning("connect", ECONNREFUSED, NULL);
        assert(xiaotai_time_us() - t0 < 300000LL);

        /* Synchronous lwip_connect() failure (pcb stays CLOSED -> getpeername() == -1)
         * with global errno clobbered to 0 -> MUST fail immediately with non-zero error! */
        resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
        atomic_store(&s_sock_fault.connect_sync_fail_errno, 0);
        const int64_t t1 = xiaotai_time_us();
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error != 0);
        assert(xiaotai_time_us() - t1 < 300000LL);

        /* err_to_errno(ERR_IF) is -1, not a negated EPERM. */
        sock_fault_reset();
        atomic_store(&s_sock_fault.connect_sync_fail_errno, EINPROGRESS);
        atomic_store(&s_sock_fault.so_error_override, -1);
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_FAIL);
        assert(resp.platform_error == EIO);
        expect_socket_warning("connect", EIO, "fd");
    }

    /* 8. P2-1 & P2-3: xiaotai_http_idle_connection() coverage:
     *   8a. select() returning rfds+efds drops immediately.
     *   8b. select() returning rfds ONLY enters real lwip_recv(MSG_PEEK):
     *       - spurious EAGAIN / 0 / EBADF with SO_ERROR==0 keeps connection alive (and consumes fault);
     *       - real SO_ERROR==ECONNRESET drops connection (and consumes fault).
     *   8c. HTTPS with buffered TLS bytes (bytes_avail > 0 or check_pending != 0) drops connection! */
    {
        sock_fault_reset();
        pthread_t tid;
        assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
        char url[64];
        snprintf(url, sizeof(url), "http://127.0.0.1:%u/idle_rst", (unsigned)port);
        uint8_t body[32] = {0};
        const xiaotai_http_request_t req = {
            .method = XIAOTAI_HTTP_GET,
            .url = url,
            .timeout_ms = 2000U,
            .keep_alive = true,
        };
        xiaotai_http_response_t resp = {.body = body, .capacity = sizeof(body)};
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK && resp.kept);

        /* 8b-1: rfds ONLY + recv(MSG_PEEK) -> -1 with EAGAIN / 0 / EBADF & SO_ERROR==0 stays idle! */
        const int peek_ok_errs[3] = {EAGAIN, 0, EBADF};
        for (size_t pe = 0U; pe < 3U; ++pe) {
            atomic_store(&s_sock_fault.select_force_rfds_only, true);
            atomic_store(&s_sock_fault.recv_inject_errno, peek_ok_errs[pe]);
            atomic_store(&s_sock_fault.recv_inject_count, 1);
            assert(xiaotai_http_idle_connection(cli));
            assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);
            atomic_store(&s_sock_fault.select_force_rfds_only, false);
        }

        /* 8b-2: rfds ONLY + recv(MSG_PEEK) -> -1 with real SO_ERROR==ECONNRESET drops! */
        atomic_store(&s_sock_fault.select_force_rfds_only, true);
        atomic_store(&s_sock_fault.recv_inject_so_error, ECONNRESET);
        atomic_store(&s_sock_fault.recv_inject_errno, 0);
        atomic_store(&s_sock_fault.recv_inject_count, 1);
        assert(!xiaotai_http_idle_connection(cli));
        assert(atomic_load(&s_sock_fault.recv_inject_count) == 0);
        sock_fault_reset();
        pthread_join(tid, NULL);

        /* 8a: select() returning rfds+efds drops immediately. */
        assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
        resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
        assert(xiaotai_http_perform(cli, &req, &resp) == XIAOTAI_OK && resp.kept);
        atomic_store(&s_sock_fault.select_force_rw_except, true);
        atomic_store(&s_sock_fault.so_error_override, ETIMEDOUT);
        assert(!xiaotai_http_idle_connection(cli));
        assert(atomic_load(&s_sock_fault.so_error_reads) == 1);
        expect_socket_warning("idle", ETIMEDOUT, "fd");
        sock_fault_reset();
        pthread_join(tid, NULL);

        /* 8c: HTTPS idle check MUST drop when mbedTLS has unread bytes_avail or check_pending! */
        for (int pending_only = 0; pending_only <= 1; ++pending_only) {
            sock_fault_reset();
            assert(pthread_create(&tid, NULL, smp_http_keepalive_server, &lfd) == 0);
            snprintf(url, sizeof(url), "https://127.0.0.1:%u/idle_tls", (unsigned)port);
            const xiaotai_http_request_t tls_req = {
                .method = XIAOTAI_HTTP_GET,
                .url = url,
                .timeout_ms = 2000U,
                .keep_alive = true,
            };
            resp = (xiaotai_http_response_t){.body = body, .capacity = sizeof(body)};
            assert(xiaotai_http_perform(cli, &tls_req, &resp) == XIAOTAI_OK && resp.kept);

            const uint8_t junk[4] = {'!', '!', '!', '!'};
            atomic_store(&s_tls.check_pending_only, pending_only != 0);
            memcpy(s_tls.pending_rx, junk, sizeof(junk));
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_len, sizeof(junk), memory_order_release);
            assert(!xiaotai_http_idle_connection(cli));
            atomic_store_explicit(&s_tls.pending_rx_len, 0U, memory_order_release);
            atomic_store_explicit(&s_tls.pending_rx_pos, 0U, memory_order_release);
            atomic_store(&s_tls.check_pending_only, false);

            pthread_join(tid, NULL);
        }
    }

    sock_fault_reset();
    xiaotai_http_destroy(cli);
    close(lfd);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_lwip_fcntl_nonblock_flags();
    test_tls_ca_concurrent_swap();
    const int http_setfl_before = atomic_load(&s_setfl_ok_calls);
    test_http();
    assert(atomic_load(&s_setfl_ok_calls) > http_setfl_before);
    assert(atomic_load(&s_setfl_enosys_calls) == 0);
    const int mqtt_setfl_before = atomic_load(&s_setfl_ok_calls);
    test_mqtt();
    assert(atomic_load(&s_setfl_ok_calls) > mqtt_setfl_before);
    assert(atomic_load(&s_setfl_enosys_calls) == 0);
    test_mqtt_keepalive();
    test_mqtt_smp_errno_and_idle();
    test_http_smp_errno();
    test_clock_service();
    assert(atomic_load(&s_setfl_enosys_calls) == 0);
    assert(atomic_load(&s_mqtt_task_bulk) >= 1U && atomic_load(&s_mqtt_task_internal) == 0U);
    assert(atomic_load(&s_ntp_task_bulk) >= 1U && atomic_load(&s_ntp_task_internal) == 0U);
    assert(xiaotai_bk_tls_set_ca_pem(NULL, 0U) == XIAOTAI_OK);
    puts("port_beken_net: ok");
    return 0;
}
