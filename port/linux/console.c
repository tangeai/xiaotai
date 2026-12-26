// SPDX-License-Identifier: MIT
/* Use an explicitly supplied terminal only. A supervised service with pipes
 * or redirected logs must never consume shell input or acquire a system UART.
 * The launcher owns termios (raw mode). Reopen the descriptors so enabling
 * nonblocking I/O does not affect inherited file descriptions. */
#include "console_internal.h"
#include "xiaotai/port/os.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <unistd.h>

static pthread_mutex_t output = PTHREAD_MUTEX_INITIALIZER;
static atomic_int rx_fd = -1, tx_fd = -1;
static _Thread_local bool yielding;

void console_io_lock(void) { pthread_mutex_lock(&output); }
void console_io_unlock(void) { pthread_mutex_unlock(&output); }
void xiaotai_console_bulk(bool active) { yielding = active; }

void xiaotai_console_info(xiaotai_console_info_t *info)
{
    if (!info) return;
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    bool present = backend || atomic_load(&tx_fd) >= 0;
    *info = (xiaotai_console_info_t){.device = backend ? backend->device : present ? "tty" : "",
                                    .present = present};
}

xiaotai_err_t console_io_open(size_t rx)
{
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    if (backend) return backend->open(rx);
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return XIAOTAI_ERR_NOT_SUPPORTED;
    int flags = O_CLOEXEC | O_NOCTTY | O_NONBLOCK;
    int in = open("/proc/self/fd/0", flags | O_RDONLY);
    if (in < 0) return XIAOTAI_FAIL;
    int out = open("/proc/self/fd/1", flags | O_WRONLY);
    if (out < 0 || !isatty(in) || !isatty(out)) {
        if (out >= 0) close(out);
        close(in);
        return XIAOTAI_FAIL;
    }
    atomic_store(&rx_fd, in);
    atomic_store(&tx_fd, out);
    return XIAOTAI_OK;
}

static int wait_until(int fd, short events, int64_t until)
{
    if (fd < 0) return -1;
    struct pollfd io = {.fd = fd, .events = events};
    for (;;) {
        int64_t left = until - xiaotai_time_us();
        int64_t ms = left <= 0 ? 0 : (left + 999) / 1000;
        int rc = poll(&io, 1, ms > INT_MAX ? INT_MAX : (int)ms);
        if (rc > 0) {
            /* A peer can hang up with its last bytes still readable. */
            if (events == POLLIN && (io.revents & POLLIN) && !(io.revents & POLLNVAL)) return 1;
            return (io.revents & (POLLNVAL | POLLHUP | POLLERR)) ? -1 : 1;
        }
        if (rc < 0 && errno != EINTR) return -1;
        if (xiaotai_time_us() >= until) return 0;
    }
}

bool console_io_connected(void)
{
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    if (backend) return backend->connected();
    return wait_until(atomic_load(&tx_fd), POLLOUT, 0) >= 0;
}

size_t console_io_read(char *data, size_t size, uint32_t timeout_ms)
{
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    if (backend) return backend->read(data, size, timeout_ms);
    int fd = atomic_load(&rx_fd);
    int64_t end = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    while (wait_until(fd, POLLIN, end) > 0) {
        ssize_t n = read(fd, data, size);
        if (n >= 0) return (size_t)n;
        if ((errno != EINTR && errno != EAGAIN) || xiaotai_time_us() >= end) break;
    }
    return 0;
}

xiaotai_err_t console_io_flush(void)
{
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    /* No stdio buffers are used on the dedicated descriptor. */
    return backend ? backend->flush() : XIAOTAI_OK;
}

xiaotai_err_t console_io_write(const char *data, size_t size, size_t *accepted)
{
    const xiaotai_console_backend_t *backend = atomic_load(&console_backend);
    if (backend) return backend->write(data, size, accepted);
    const int fd = atomic_load(&tx_fd);
    const int64_t timeout = XIAOTAI_CONSOLE_WRITE_TIMEOUT_MS * 1000;
    int64_t end = xiaotai_time_us() + timeout;
    *accepted = 0;
    while (*accepted < size) {
        int rc = wait_until(fd, POLLOUT, end);
        if (rc < 0) return XIAOTAI_FAIL;
        if (!rc) return XIAOTAI_ERR_TIMEOUT;
        ssize_t n = write(fd, data + *accepted, size - *accepted);
        if (n > 0) {
            *accepted += (size_t)n;
            end = xiaotai_time_us() + timeout;
        } else if (!n || (errno != EINTR && errno != EAGAIN)) {
            return XIAOTAI_FAIL;
        } else if (xiaotai_time_us() >= end) return XIAOTAI_ERR_TIMEOUT;
    }
    if (yielding) sched_yield();
    return XIAOTAI_OK;
}
