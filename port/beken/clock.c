// SPDX-License-Identifier: MIT
/* Wall-clock and NTP sync service backend on Beken BK7258 (AON RTC + lwIP UDP)
 * under port/common/clock_gate.c and port/common/clock_ntp.c.
 *
 * Implements both clock_parallel_probe() and an asynchronous background NTP
 * sync service (clock_service_start()) so xiaotai_clock_sync() operates
 * reliably in both probe=true and probe=false configurations. */
#include "clock_internal.h"
#include "bk_internal.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"

#include <driver/aon_rtc.h>
#include <errno.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>
_Static_assert(O_NONBLOCK == 1, "lwIP O_NONBLOCK must be 1; do not include <fcntl.h>");
#include <stdatomic.h>
#include <string.h>
#include <sys/time.h>

#define BK_CLOCK_SVC_STACK 4096U
#define BK_CLOCK_SVC_PRIO 3U
#define BK_CLOCK_RESYNC_INTERVAL_MS 3600000U
#define BK_CLOCK_RETRY_INTERVAL_MS 3000U

static clock_servers_t s_svc_servers;
static bool s_svc_release_after;
static xiaotai_task_t s_svc_task;
static atomic_bool s_svc_running XIAOTAI_BK_SPINLOCK_ATTR;
static atomic_bool s_svc_stop XIAOTAI_BK_SPINLOCK_ATTR;

static int64_t tv_to_ms(const struct timeval *tv)
{
    return (int64_t)tv->tv_sec * 1000 + (int64_t)tv->tv_usec / 1000;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
int _gettimeofday(struct timeval *tv, void *tz);
#endif

/* Newlib's gettimeofday() and time() reach the platform wall clock through
 * _gettimeofday(). BK-AVDK does not provide that syscall in this configuration
 * and otherwise falls back to libnosys (which returns -1 / ENOSYS, leaving
 * caller stack timevals uninitialized). Bridge it to AON RTC so libc time()
 * and vendored libTiRTC.a (SA_time / Logf) always read valid wall-clock time. */
int _gettimeofday(struct timeval *tv, void *tz)
{
    if (!tv) {
        errno = EINVAL;
        return -1;
    }
    const bk_err_t rc = bk_rtc_gettimeofday(tv, tz);
    if (rc != BK_OK) {
        errno = EIO;
        return -1;
    }
    return 0;
}

int64_t clock_wall_ms(void)
{
    struct timeval tv = {0};
    return bk_rtc_gettimeofday(&tv, NULL) == 0 ? tv_to_ms(&tv) : 0;
}

bool clock_wall_set(int64_t unix_ms)
{
    if (unix_ms < 0) return false;
    const time_t sec = (time_t)(unix_ms / 1000);
    if ((int64_t)sec != unix_ms / 1000) return false;
    const struct timeval tv = {
        .tv_sec = sec,
        .tv_usec = (suseconds_t)((unix_ms % 1000) * 1000),
    };
    return bk_rtc_settimeofday(&tv, NULL) == 0;
}

uint32_t clock_service_budget(size_t servers)
{
    return ((uint32_t)servers + 1U) * 3000U;
}

static void clock_service_worker(void *arg)
{
    (void)arg;
    clock_service_started(true);

    if (s_svc_release_after) {
        clock_service_stopped();
        atomic_store_explicit(&s_svc_running, false, memory_order_release);
        xiaotai_task_exit();
    }

    while (!atomic_load_explicit(&s_svc_stop, memory_order_acquire)) {
        int64_t sample = 0;
        uint32_t invalid = 0U;
        if (clock_parallel_probe(&s_svc_servers, &sample, &invalid)) {
            const int64_t before = clock_wall_ms();
            const bool set_ok = clock_wall_set(sample);
            const bool stop = clock_service_answer(before, set_ok ? sample : 0);
            if (stop || !s_svc_servers.keep_running) break;
            for (uint32_t waited = 0U;
                 waited < BK_CLOCK_RESYNC_INTERVAL_MS &&
                 !atomic_load_explicit(&s_svc_stop, memory_order_acquire);
                 waited += 50U) {
                (void)xiaotai_task_wait_notify(50U);
            }
        } else {
            if (!s_svc_servers.keep_running) {
                (void)clock_service_answer(clock_wall_ms(), 0);
                break;
            }
            for (uint32_t waited = 0U;
                 waited < BK_CLOCK_RETRY_INTERVAL_MS &&
                 !atomic_load_explicit(&s_svc_stop, memory_order_acquire);
                 waited += 50U) {
                (void)xiaotai_task_wait_notify(50U);
            }
        }
    }

    clock_service_stopped();
    atomic_store_explicit(&s_svc_running, false, memory_order_release);
    xiaotai_task_exit();
}

bool clock_service_start(const clock_servers_t *servers, bool release_after_start)
{
    if (!servers || servers->count == 0U) return false;
    if (atomic_exchange_explicit(&s_svc_running, true, memory_order_acq_rel)) return true;

    s_svc_servers = *servers;
    s_svc_release_after = release_after_start;
    atomic_store_explicit(&s_svc_stop, false, memory_order_release);

    const xiaotai_task_config_t tcfg = {
        .name = "bk_ntp_svc",
        .entry = clock_service_worker,
        .arg = NULL,
        .stack_bytes = BK_CLOCK_SVC_STACK,
        .stack = XIAOTAI_MEM_BULK,
        .priority = BK_CLOCK_SVC_PRIO,
        .core = XIAOTAI_CORE_ANY,
    };
    if (xiaotai_task_create(&tcfg, &s_svc_task) != XIAOTAI_OK) {
        atomic_store_explicit(&s_svc_running, false, memory_order_release);
        return false;
    }
    return true;
}

void clock_service_poll(void) {}
void clock_service_wait_timed_out(void) {}

typedef struct {
    int fd;
    uint64_t cookie;
    int64_t sent_us;
} ntp_peer_t;

static int open_ntp_peer(ntp_peer_t *peer, const char *host)
{
    struct addrinfo hints = {0};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo *res = NULL;
    if (lwip_getaddrinfo(host, "123", &hints, &res) != 0 || !res) return -1;

    int fd = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        lwip_freeaddrinfo(res);
        return -1;
    }
    int flags = lwip_fcntl(fd, F_GETFL, 0);
    if (flags < 0 || lwip_fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0 ||
        lwip_connect(fd, res->ai_addr, res->ai_addrlen) != 0) {
        lwip_close(fd);
        lwip_freeaddrinfo(res);
        return -1;
    }
    lwip_freeaddrinfo(res);

    const int64_t wall = clock_wall_ms();
    const uint32_t seconds = (uint32_t)((wall > 0 ? (uint64_t)wall / 1000U : 0U) + 2208988800ULL);
    const uint32_t fraction = xiaotai_random();
    peer->cookie = ((uint64_t)seconds << 32) | (fraction ? fraction : 1U);
    peer->sent_us = xiaotai_time_us();

    uint8_t packet[CLOCK_NTP_BYTES];
    clock_ntp_request(packet, peer->cookie);
    if (lwip_send(fd, packet, sizeof(packet), 0) == (ssize_t)sizeof(packet)) return fd;
    lwip_close(fd);
    return -1;
}

bool clock_parallel_probe(const clock_servers_t *servers, int64_t *unix_ms, uint32_t *invalid)
{
    if (!servers || !unix_ms || !invalid || servers->count == 0U) return false;
    ntp_peer_t peers[XIAOTAI_CLOCK_SERVERS_MAX];
    for (size_t i = 0U; i < servers->count; ++i) {
        peers[i] = (ntp_peer_t){.fd = -1};
        peers[i].fd = open_ntp_peer(&peers[i], servers->servers[i]);
    }

    int64_t deadline = xiaotai_time_us() + 3000000;
    uint64_t samples[XIAOTAI_CLOCK_SERVERS_MAX];
    size_t n = 0U;

    while (xiaotai_time_us() < deadline) {
        fd_set rfds;
        FD_ZERO(&rfds);
        int max_fd = -1;
        for (size_t i = 0U; i < servers->count; ++i) {
            if (peers[i].fd >= 0) {
                FD_SET(peers[i].fd, &rfds);
                if (peers[i].fd > max_fd) max_fd = peers[i].fd;
            }
        }
        if (max_fd < 0) break;

        int64_t left = deadline - xiaotai_time_us();
        if (left <= 0) break;
        struct timeval wait = {.tv_sec = (time_t)(left / 1000000), .tv_usec = (suseconds_t)(left % 1000000)};
        const int ready = lwip_select(max_fd + 1, &rfds, NULL, NULL, &wait);
        if (ready <= 0) continue;

        for (size_t i = 0U; i < servers->count; ++i) {
            if (peers[i].fd < 0 || !FD_ISSET(peers[i].fd, &rfds)) continue;
            uint8_t packet[CLOCK_NTP_BYTES];
            const ssize_t got = lwip_recv(peers[i].fd, packet, sizeof(packet), 0);
            const int64_t received = xiaotai_time_us();
            if (got < 0 || received > deadline) continue;
            if (clock_ntp_answer(packet, (size_t)got, peers[i].cookie,
                                 (uint64_t)(received - peers[i].sent_us), &samples[n])) {
                lwip_close(peers[i].fd);
                peers[i].fd = -1;
                if (++n == 1U && received + 500000 < deadline) deadline = received + 500000;
            } else {
                ++(*invalid);
            }
        }
    }

    for (size_t i = 0U; i < servers->count; ++i) {
        if (peers[i].fd >= 0) lwip_close(peers[i].fd);
    }
    if (n == 0U) return false;
    uint64_t mean_us = 0U;
    if (!clock_ntp_mean(samples, n, &mean_us)) {
        ++(*invalid);
        return false;
    }
    *unix_ms = (int64_t)(mean_us / 1000U);
    return true;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void clock_bk_test_shutdown(void)
{
    atomic_store_explicit(&s_svc_stop, true, memory_order_release);
    if (atomic_load_explicit(&s_svc_running, memory_order_acquire)) {
        xiaotai_task_notify(&s_svc_task);
    }
    while (atomic_load_explicit(&s_svc_running, memory_order_acquire)) {
        xiaotai_delay_ms(2U);
    }
}
#endif
