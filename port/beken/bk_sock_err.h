// SPDX-License-Identifier: MIT
#pragma once
/* Per-socket error verification helpers for port/beken/{mqtt,http}.c.
 *
 * BK-AVDK 398cab28: sockets.c:44,286-289 and sockets_priv.h:94-96
 * store nonzero errors in one shared int, not in a per-task or per-fd slot.
 * Snapshot errno immediately, but never use it as proof of socket state.
 * SO_ERROR drains netconn.pending_err (api_lib.c:1139-1150); synchronous
 * ERR_INPROGRESS and ERR_WOULDBLOCK are not recorded there. */
#include <components/log.h>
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

static inline bool bk_sock_err_is_retry_code(int err)
{
    return err == EAGAIN || err == EWOULDBLOCK || err == EINPROGRESS || err == EINTR;
}

/* Read the pending error once per decision, before any diagnostic. ERR_IF
 * maps to -1 in err.c:61, not to a negated POSIX errno. */
static inline int bk_sock_pending_error(int fd)
{
    if (!bk_sock_fd_valid(fd)) return EBADF;
    int err = 0;
    socklen_t len = sizeof(err);
    if (lwip_getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) != 0) return EBADF;
    if (err < 0) return EIO;
    return bk_sock_err_is_retry_code(err) ? 0 : err;
}

/* Distinguish fd probes from inferred state and shared errno hints. Neither
 * the logger nor its callers need a second SO_ERROR read. */
static inline bool bk_sock_failure(const char *op, int fd, int ret, int err,
                                   const char *source, int *out_err)
{
    if (out_err) *out_err = err;
    BK_LOGW("bk_sock", "op=%s fd=%d ret=%d err=%d src=%s\n", op, fd, ret, err, source);
    return false;
}

/* Setup failed before a usable connection existed. Only the captured hint
 * is available for diagnostics. Never turn it into a retry decision. */
static inline int bk_sock_setup_error(const char *op, int fd, int saved_err)
{
    if (saved_err <= 0 || bk_sock_err_is_retry_code(saved_err)) return EIO;
    bk_sock_failure(op, fd, -1, saved_err, "hint", NULL);
    return saved_err;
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

/* 1: ready (drain buffered I/O first), 0: timeout or healthy interruption,
 * -1: terminal failure with its resolved error. Never re-read SO_ERROR
 * after a failed wait: the caller already owns the consumed result. */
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
#ifdef XIAOTAI_BEKEN_HOST_TEST
    /* POSIX select can be interrupted. This SDK's lwip_select has no
     * EINTR path, so a foreign EINTR must not hide a failed target wait. */
    const bool interrupted = r < 0 && errno == EINTR;
#endif
    if (r == 0) return 0;
    if (r > 0 && FD_ISSET(fd, &io_fds)) return 1;
    if (r > 0 && !FD_ISSET(fd, &err_fds)) return 0;

    const int err = bk_sock_pending_error(fd);
#ifdef XIAOTAI_BEKEN_HOST_TEST
    if (!err && interrupted && !bk_sock_has_except_error(fd)) return 0;
#endif
    const int fallback = r < 0 ? EIO : ECONNRESET;
    bk_sock_failure(for_write ? "wait_tx" : "wait_rx", fd, r, err ? err : fallback,
                    err ? "fd" : "state", out_err);
    return -1;
}

/* Negative TCP I/O only. Zero (FIN) and positive progress belong to the
 * caller. A zero SO_ERROR does not by itself establish would-block. */
static inline bool bk_sock_is_would_block(int fd, bool is_send, int saved_err,
                                          uint32_t *spurious_cnt, int *out_err)
{
    const char *op = is_send ? "send" : "recv";
    const int err = bk_sock_pending_error(fd);
    if (err) return bk_sock_failure(op, fd, -1, err, "fd", out_err);
    if (bk_sock_has_except_error(fd)) return bk_sock_failure(op, fd, -1, ECONNRESET, "state", out_err);
    if (!bk_sock_peer_connected(fd)) return bk_sock_failure(op, fd, -1, ENOTCONN, "state", out_err);

    /* api_msg.c:1769-1795: ERR_RTE may follow a successful tcp_write.
     * No socket probe identifies those queued bytes. Fail closed on the
     * SDK's route hint to avoid resending them. Other tasks' EPIPE etc.
     * are not results of this SDK's TCP err_to_errno table. */
    if (is_send && saved_err == EHOSTUNREACH) {
        return bk_sock_failure(op, fd, -1, saved_err, "hint", out_err);
    }
    if (spurious_cnt) {
        if (*spurious_cnt >= BK_SOCK_MAX_SPURIOUS_RETRIES) {
            if (saved_err > 0 && !bk_sock_err_is_retry_code(saved_err)) {
                return bk_sock_failure(op, fd, -1, saved_err, "hint", out_err);
            }
            if (out_err) *out_err = EIO;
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
    const int err = bk_sock_pending_error(fd);
    if (err) return bk_sock_failure("connect", fd, -1, err, "fd", out_err);
    if (bk_sock_has_except_error(fd)) {
        return bk_sock_failure("connect", fd, -1, ECONNREFUSED, "state", out_err);
    }
    /* Even a route error may belong to a different task. A live SYN_SENT
     * PCB takes precedence. A synchronous failure leaves the PCB CLOSED. */
    if (bk_sock_peer_connected(fd)) return true;
#ifdef XIAOTAI_BEKEN_HOST_TEST
    /* POSIX getpeername() may fail during SYN_SENT. */
    if (saved_err == EINPROGRESS) return true;
#endif
    const bool hint = saved_err > 0 && !bk_sock_err_is_retry_code(saved_err);
    return bk_sock_failure("connect", fd, -1, hint ? saved_err : EIO,
                           hint ? "hint" : "state", out_err);
}

/* A writable fd can also signal a failed asynchronous connect. */
static inline bool bk_sock_connect_finished_ok(int fd, int *out_err)
{
    const int err = bk_sock_pending_error(fd);
    if (err) return bk_sock_failure("connect", fd, -1, err, "fd", out_err);
    if (bk_sock_has_except_error(fd)) {
        return bk_sock_failure("connect", fd, -1, ECONNREFUSED, "state", out_err);
    }
    if (!bk_sock_peer_connected(fd)) {
        return bk_sock_failure("connect", fd, -1, ENOTCONN, "state", out_err);
    }
    if (out_err) *out_err = 0;
    return true;
}
