// SPDX-License-Identifier: MIT
#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "xiaotai/port/console.h"
#include <assert.h>
#include <fcntl.h>
#include <poll.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#ifdef XIAOTAI_TEST_POLL_HANGUP
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 16))
#define XIAOTAI_TEST_HAS_GLIBC_POLL_CHK 1
#if !defined(__USE_FORTIFY_LEVEL) || __USE_FORTIFY_LEVEL == 0
extern int __poll_chk(struct pollfd *, nfds_t, int, size_t);
#endif
#endif
static bool with_hangup;
static unsigned poll_hangup_injects;
static void inject_hangup(struct pollfd *fds, nfds_t count, int rc)
{
    if (with_hangup && rc > 0 && count == 1 && (fds->revents & POLLIN)) {
        fds->revents |= POLLHUP;
        with_hangup = false;
        ++poll_hangup_injects;
    }
}
int __real_poll(struct pollfd *, nfds_t, int);
int __wrap_poll(struct pollfd *fds, nfds_t count, int ms)
{
    int rc = __real_poll(fds, count, ms);
    inject_hangup(fds, count, rc);
    return rc;
}
#ifdef XIAOTAI_TEST_HAS_GLIBC_POLL_CHK
int __real___poll_chk(struct pollfd *, nfds_t, int, size_t);
int __wrap___poll_chk(struct pollfd *fds, nfds_t count, int ms, size_t fdslen)
{
    int rc = __real___poll_chk(fds, count, ms, fdslen);
    inject_hangup(fds, count, rc);
    return rc;
}
#endif
#endif

int main(void)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    assert(master >= 0 && !grantpt(master) && !unlockpt(master));
    int slave = open(ptsname(master), O_RDWR | O_NOCTTY);
    assert(slave >= 0);
    struct termios raw;
    assert(!tcgetattr(slave, &raw));
    cfmakeraw(&raw);
    assert(!tcsetattr(slave, TCSANOW, &raw));
    int out = dup(STDOUT_FILENO);
    assert(out >= 0 && dup2(slave, STDIN_FILENO) == 0 && dup2(slave, STDOUT_FILENO) == 1);
    close(slave);
    assert(xiaotai_console_write("A", 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK);
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK);
    xiaotai_console_info_t info;
    xiaotai_console_info(&info);
    assert(info.present && info.device && *info.device);
    char data[32] = {0};
    assert(xiaotai_console_read(data, sizeof(data), 8) == 0);
    /* PTYs are byte streams. Force CR and LF into different reads and
     * require the following byte to survive CRLF folding. */
    assert(write(master, "A\r\nB", 4) == 4);
    for (size_t i = 0; i < 3; ++i) assert(xiaotai_console_read(data + i, 1, 300) == 1);
    assert(!memcmp(data, "A\nB", 3));
    xiaotai_console_record_begin();
    xiaotai_console_bulk(true);
    assert(xiaotai_console_write("ok\r", 3) == XIAOTAI_OK);
    assert(xiaotai_console_write("\n", 1) == XIAOTAI_OK);
    xiaotai_console_bulk(false);
    xiaotai_console_record_end();
    struct pollfd stream = {.fd = master, .events = POLLIN};
    for (size_t i = 0; i < 4; ++i) {
        assert(poll(&stream, 1, 300) == 1 && (stream.revents & POLLIN));
        assert(read(master, data + i, 1) == 1);
    }
    assert(!memcmp(data, "ok\r\n", 4));
    xiaotai_console_stats_t st;
    xiaotai_console_stats(&st);
    assert(st.connected && st.rx_bytes == 4 && st.tx_bytes == 4);
#ifdef XIAOTAI_TEST_POLL_HANGUP
    assert(write(master, "Z", 1) == 1);
    with_hangup = true;
    assert(xiaotai_console_read(data, 1, 300) == 1 && data[0] == 'Z' && !with_hangup);
    assert(poll_hangup_injects == 1U);
#ifdef XIAOTAI_TEST_HAS_GLIBC_POLL_CHK
    /* Exercise glibc __poll_chk interception directly so -O0 builds also
     * verify that _FORTIFY_SOURCE poll() lowering cannot bypass POLLHUP injection. */
    assert(xiaotai_console_write("Q", 1) == XIAOTAI_OK);
    stream = (struct pollfd){.fd = master, .events = POLLIN};
    with_hangup = true;
    assert(__poll_chk(&stream, 1, 300, sizeof(stream)) == 1 &&
           (stream.revents & (POLLIN | POLLHUP)) == (POLLIN | POLLHUP) &&
           !with_hangup && poll_hangup_injects == 2U);
    assert(read(master, data, 1) == 1 && data[0] == 'Q');
#endif
#endif

    /* A stalled consumer must not block the writer indefinitely. */
    static char payload[262144];
    assert(xiaotai_console_write(payload, sizeof(payload)) == XIAOTAI_ERR_TIMEOUT);
    xiaotai_console_stats(&st);
    assert(st.tx_timeouts == 1 && st.tx_dropped > 0);
    close(master);
    assert(xiaotai_console_write("x", 1) == XIAOTAI_FAIL);
    assert(dup2(out, STDOUT_FILENO) == 1);
    close(out);
    puts("console: Linux PTY, records, line discipline, disconnect and bounded write passed");
}
