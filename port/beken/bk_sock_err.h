// SPDX-License-Identifier: MIT
#pragma once
/* Per-socket error verification helpers for port/beken/{mqtt,http}.c.
 *
 * BK-AVDK lwip_intf_v2_1 defines a single process-wide global `int errno`
 * (.bss.errno in sockets.c), and vendored libTiRTC.a links directly against
 * that global symbol (`U errno`). On dual-core BK7258 SMP, concurrent lwIP
 * calls from rtc_thread or other tasks can overwrite global `errno` to 0 (or
 * another task's error code) between a non-blocking lwIP call returning -1
 * and the caller inspecting `errno`.
 *
 * These helpers re-verify socket health using per-socket lwIP state
 * (SO_ERROR, select exceptfds/errevent, and getpeername) without relying
 * solely on global `errno`, while rejecting send-side routing/shutdown fatal
 * errors immediately and keeping zero-progress retries bounded with short
 * backoff. */
#include <errno.h>
#include <lwip/sockets.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BK_SOCK_MAX_SPURIOUS_RETRIES 16U

#if defined(LWIP_SOCKET_OFFSET) && (LWIP_SOCKET_OFFSET > 0)
#define BK_SOCK_FD_MIN (LWIP_SOCKET_OFFSET)
#else
#define BK_SOCK_FD_MIN 0
#endif

#ifdef LWIP_SELECT_MAXNFDS
#define BK_SOCK_FD_LIMIT (LWIP_SELECT_MAXNFDS)
#else
#define BK_SOCK_FD_LIMIT ((FD_SETSIZE) + BK_SOCK_FD_MIN)
#endif

/* Check both lower bound (LWIP_SOCKET_OFFSET) and upper bound against both
 * LWIP_SELECT_MAXNFDS and the fd_set bitmap width (FD_SETSIZE). */
static inline bool bk_sock_fd_valid(int fd)
{
    return fd >= BK_SOCK_FD_MIN && fd < (int)BK_SOCK_FD_LIMIT &&
           (fd - BK_SOCK_FD_MIN) < (int)FD_SETSIZE;
}

/* Bounded backoff (ms) for consecutive zero-progress would-block returns
 * (e.g. transient PBUF_RAM / MEMP_TCP_SEG exhaustion during BK7258 dual-core
 * H.264 IDR bursts when select(wfds) still reports sendevent == 1).
 *
 * Across BK_SOCK_MAX_SPURIOUS_RETRIES (16) retries:
 *   cnt == 1: 0 ms (normal first EAGAIN lets select() wait with zero latency)
 *   cnt == 2: 1 ms, cnt == 3: 2 ms, cnt == 4: 4 ms, cnt >= 5: 8 ms
 * Total worst-case backoff: 0 + 1 + 2 + 4 + 12*8 = 103 ms — covers 20–100 ms
 * IDR pbuf spikes without dropping healthy connections while tripping broken
 * sockets well under 500 ms without 100% CPU tight-loop spinning. */
static inline uint32_t bk_sock_retry_backoff_ms(uint32_t spurious_cnt)
{
    if (spurious_cnt < 2U) return 0U;
    if (spurious_cnt == 2U) return 1U;
    if (spurious_cnt == 3U) return 2U;
    if (spurious_cnt == 4U) return 4U;
    return 8U;
}

/* Routing-failure errors indicating network/route unavailability. */
static inline bool bk_sock_err_is_route_fatal(int err)
{
    switch (err) {
    case EHOSTUNREACH:
#ifdef ENETUNREACH
    case ENETUNREACH:
#endif
#ifdef ENETDOWN
    case ENETDOWN:
#endif
        return true;
    default:
        return false;
    }
}

/* Unambiguous routing/write-shutdown fatal errors for lwip_send() ONLY:
 * retrying lwip_send() after lwIP ERR_RTE (EHOSTUNREACH) would duplicate
 * payload already queued into pcb->unsent before tcp_output() failed.
 * EBADF / EINVAL are intentionally excluded because lwip_getsockopt(SO_ERROR)
 * already validates descriptor/socket state per-socket without trusting
 * process-global errno.
 *
 * Physical ABI boundary: on BK-AVDK lwIP 2.1.2 with a single global
 * `.bss.errno` (required by vendored libTiRTC.a), if lwip_send() hits ERR_RTE
 * (which leaves SO_ERROR == 0, sock->errevent == 0, and PCB ESTABLISHED) AND
 * another SMP core overwrites global `errno` to 0 / EAGAIN before the caller
 * reads it, no per-socket lwIP API can distinguish that single call from
 * transient ERR_MEM / EAGAIN. Bounded retries + backoff prevent infinite
 * spinning, while any un-clobbered ERR_RTE / EHOSTUNREACH fails immediately
 * on the first attempt. */
static inline bool bk_sock_err_is_send_fatal(int err)
{
    if (bk_sock_err_is_route_fatal(err)) return true;
    switch (err) {
    case EPIPE:
#ifdef ESHUTDOWN
    case ESHUTDOWN:
#endif
        return true;
    default:
        return false;
    }
}

static inline bool bk_sock_err_is_retry_code(int err)
{
    return err == EAGAIN || err == EWOULDBLOCK || err == EINTR;
}

/* On BK-AVDK lwIP 2.1.2 (api_msg.c:1926-1942), lwip_getpeername() returns 0
 * iff pcb.tcp != NULL and pcb.tcp->state is neither CLOSED nor LISTEN
 * (i.e. SYN_SENT / ESTABLISHED / etc.). It returns -1 (ENOTCONN) when a
 * synchronous connect() failed or the TCP PCB was already torn down. */
static inline bool bk_sock_peer_connected(int fd)
{
    if (!bk_sock_fd_valid(fd)) return false;
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    return lwip_getpeername(fd, (struct sockaddr *)&peer, &plen) == 0;
}

/* Non-blocking check for latched per-socket exception state (lwIP sock->errevent)
 * or invalid descriptor. Never sleeps; returns true if the socket has an error. */
static inline bool bk_sock_has_except_error(int fd)
{
    if (!bk_sock_fd_valid(fd)) return true;
    fd_set efds;
    FD_ZERO(&efds);
    FD_SET(fd, &efds);
    struct timeval zero_tv = {.tv_sec = 0, .tv_usec = 0};
    const int r = lwip_select(fd + 1, NULL, NULL, &efds, &zero_tv);
    return (r < 0) || (r > 0 && FD_ISSET(fd, &efds));
}

/* Wait up to timeout_ms for fd readability/writability or socket exception.
 * On negative return, if out_err != NULL, stores any per-socket SO_ERROR
 * consumed during inspection (or EBADF for invalid fd, 0 if none was latched)
 * so callers never lose a consume-on-read lwIP SO_ERROR.
 * Returns:
 *   1  if requested I/O direction is ready (caller should drain/check SO_ERROR),
 *   0  if timed out cleanly (or interrupted by EINTR on a healthy socket),
 *  -1  if fd is invalid, select failed, or only an exception event is set. */
static inline int bk_sock_wait_ready(int fd, bool for_write, uint32_t timeout_ms, int *out_err)
{
    if (out_err) *out_err = 0;
    if (!bk_sock_fd_valid(fd)) {
        if (out_err) *out_err = EBADF;
        return -1;
    }
    fd_set io_fds;
    fd_set err_fds;
    FD_ZERO(&io_fds);
    FD_ZERO(&err_fds);
    FD_SET(fd, &io_fds);
    FD_SET(fd, &err_fds);
    struct timeval tv = {
        .tv_sec = (time_t)(timeout_ms / 1000U),
        .tv_usec = (suseconds_t)((timeout_ms % 1000U) * 1000U),
    };
    const int r = lwip_select(fd + 1,
                              for_write ? NULL : &io_fds,
                              for_write ? &io_fds : NULL,
                              &err_fds,
                              &tv);
    const int err = errno;
    if (r < 0) {
        if (err == EINTR) {
            int so_err = 0;
            socklen_t slen = sizeof(so_err);
            if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) {
                if (out_err) *out_err = EBADF;
                return -1;
            }
            if (so_err != 0) {
                if (out_err) *out_err = so_err;
                return -1;
            }
            if (!bk_sock_has_except_error(fd)) {
                return 0;
            }
            return -1;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (out_err && lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err != 0) {
            *out_err = so_err;
        }
        return -1;
    }
    if (r == 0) return 0;
    if (FD_ISSET(fd, &io_fds)) return 1;
    if (FD_ISSET(fd, &err_fds)) {
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (out_err && lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err != 0) {
            *out_err = so_err;
        }
        return -1;
    }
    return 0;
}

/* Classify a negative return (n < 0) from non-blocking lwip_recv()/lwip_send().
 * Callers MUST handle n == 0 (peer FIN EOF) BEFORE calling this helper, and
 * MUST reset *spurious_cnt = 0U ONLY when actual I/O progress (n > 0) occurs.
 *
 * Always validates fd and SO_ERROR per-socket BEFORE inspecting global
 * saved_err:
 *   - recv (is_send == false): never fails early on global saved_err alone;
 *     relies on getsockopt(SO_ERROR), exceptfds, getpeername(), and bounded
 *     retries.
 *   - send (is_send == true): after getsockopt(SO_ERROR) proves fd validity,
 *     fails immediately on routing/write-shutdown errors (EHOSTUNREACH /
 *     ENETUNREACH / ENETDOWN / EPIPE / ESHUTDOWN) to avoid duplicating
 *     pcb->unsent payload.
 *
 * Returns true if the call should be treated as retryable EAGAIN/WANT_*,
 * false if the socket has a real error (precise error stored in *out_err). */
static inline bool bk_sock_is_would_block(int fd, bool is_send, int saved_err,
                                          uint32_t *spurious_cnt, int *out_err)
{
    if (out_err) *out_err = saved_err;
    if (!bk_sock_fd_valid(fd)) {
        if (out_err && (*out_err == 0 || bk_sock_err_is_retry_code(*out_err))) {
            *out_err = EBADF;
        }
        return false;
    }

    int so_err = 0;
    socklen_t slen = sizeof(so_err);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) {
        if (out_err && (*out_err == 0 || bk_sock_err_is_retry_code(*out_err))) {
            *out_err = EBADF;
        }
        return false;
    }
    if (so_err != 0) {
        if (out_err) *out_err = so_err;
        return false;
    }
    if (is_send && bk_sock_err_is_send_fatal(saved_err)) {
        return false;
    }
    if (bk_sock_has_except_error(fd)) {
        if (out_err && (*out_err == 0 || bk_sock_err_is_retry_code(*out_err))) {
            *out_err = ECONNRESET;
        }
        return false;
    }
    if (!bk_sock_peer_connected(fd)) {
        if (out_err && (*out_err == 0 || bk_sock_err_is_retry_code(*out_err))) {
            *out_err = ENOTCONN;
        }
        return false;
    }

    /* Bound consecutive zero-progress -1 returns (even if another SMP task
     * overwrote global errno to EAGAIN) so a broken route/socket whose select
     * returns immediately ready can never spin at 100% CPU until timeout. */
    if (spurious_cnt) {
        if (*spurious_cnt >= BK_SOCK_MAX_SPURIOUS_RETRIES) {
            if (out_err && (*out_err == 0 || bk_sock_err_is_retry_code(*out_err))) {
                *out_err = EIO;
            }
            return false;
        }
        ++(*spurious_cnt);
    }
    return true;
}

static inline bool bk_sock_recv_is_would_block(int fd, int saved_err,
                                               uint32_t *spurious_cnt, int *out_err)
{
    return bk_sock_is_would_block(fd, false, saved_err, spurious_cnt, out_err);
}

static inline bool bk_sock_send_is_would_block(int fd, int saved_err,
                                               uint32_t *spurious_cnt, int *out_err)
{
    return bk_sock_is_would_block(fd, true, saved_err, spurious_cnt, out_err);
}

/* Classify a non-zero return from non-blocking lwip_connect().
 * Returns true if TCP connection setup is in progress and the caller should wait
 * for writability then verify completion with bk_sock_connect_finished_ok(). */
static inline bool bk_sock_connect_in_progress(int fd, int saved_err, int *out_err)
{
    if (out_err) *out_err = saved_err;
    if (!bk_sock_fd_valid(fd)) {
        if (out_err && (*out_err == 0 || *out_err == EINPROGRESS ||
                        bk_sock_err_is_retry_code(*out_err))) {
            *out_err = EBADF;
        }
        return false;
    }

    int so_err = 0;
    socklen_t slen = sizeof(so_err);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) {
        if (out_err && (*out_err == 0 || *out_err == EINPROGRESS ||
                        bk_sock_err_is_retry_code(*out_err))) {
            *out_err = EBADF;
        }
        return false;
    }
    if (so_err != 0) {
        if (out_err) *out_err = so_err;
        return false;
    }
    if (bk_sock_has_except_error(fd)) {
        if (out_err && (*out_err == 0 || *out_err == EINPROGRESS ||
                        bk_sock_err_is_retry_code(*out_err))) {
            *out_err = ECONNREFUSED;
        }
        return false;
    }
    /* Only reject routing errors early from saved_err; EBADF/EINVAL/EPIPE/
     * ESHUTDOWN are already covered per-socket by getsockopt() above and
     * bk_sock_peer_connected() below, preventing cross-core errno clobber
     * from killing a valid SYN_SENT handshake. */
    if (bk_sock_err_is_route_fatal(saved_err)) {
        return false;
    }

    /* On BK-AVDK lwIP 2.1.2, a non-blocking connect() that actually sent SYN
     * leaves pcb->state == SYN_SENT (or ESTABLISHED), where lwip_getpeername()
     * returns 0. Any synchronous failure (ERR_RTE/ERR_MEM/ERR_BUF/ERR_USE)
     * leaves pcb->state == CLOSED, so lwip_getpeername() fails immediately
     * even if another SMP core overwrote global errno to 0/EAGAIN/EINPROGRESS. */
    if (bk_sock_peer_connected(fd)) {
        return true;
    }
#ifdef XIAOTAI_BEKEN_HOST_TEST
    /* On POSIX non-loopback sockets, getpeername() returns ENOTCONN during SYN_SENT. */
    if (saved_err == EINPROGRESS) {
        return true;
    }
#endif
    if (out_err && (*out_err == 0 || *out_err == EINPROGRESS ||
                    bk_sock_err_is_retry_code(*out_err))) {
        *out_err = EHOSTUNREACH;
    }
    return false;
}

/* Verify that a non-blocking TCP connect() actually succeeded after select()
 * reported writability. Stores precise error in *out_err on failure. */
static inline bool bk_sock_connect_finished_ok(int fd, int *out_err)
{
    if (!bk_sock_fd_valid(fd)) {
        if (out_err) *out_err = EBADF;
        return false;
    }
    int so_err = 0;
    socklen_t slen = sizeof(so_err);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) != 0) {
        if (out_err) *out_err = EBADF;
        return false;
    }
    if (so_err != 0) {
        if (out_err) *out_err = so_err;
        return false;
    }
    if (bk_sock_has_except_error(fd)) {
        if (out_err) *out_err = ECONNREFUSED;
        return false;
    }
    if (!bk_sock_peer_connected(fd)) {
        if (out_err) *out_err = ENOTCONN;
        return false;
    }
    if (out_err) *out_err = 0;
    return true;
}

/* Query best-effort per-socket error code after a wait/select failure. */
static inline int bk_sock_read_error(int fd, int fallback_err)
{
    if (!bk_sock_fd_valid(fd)) return EBADF;
    int so_err = 0;
    socklen_t slen = sizeof(so_err);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err != 0) {
        return so_err;
    }
    return fallback_err;
}
