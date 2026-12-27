// SPDX-License-Identifier: MIT
// Run separately because stdout is redirected to a pipe with no readers.
// cc -pthread -fsanitize=address,undefined -Iport/include port/host/tests/console_sigpipe_test.c
//    "$BUILD_DIR/sanitized/components/port/libxiaotai_port.a" -o "$BUILD_DIR/sigpipe"
#define _POSIX_C_SOURCE 200809L
#include "xiaotai/port/console.h"
#include <assert.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <unistd.h>

static void broken_flush(void)
{
    clearerr(stdout);
    assert(fputs("buffered", stdout) >= 0);
    assert(xiaotai_console_write("x", 1) == XIAOTAI_FAIL);
    assert(ferror(stdout));
}

int main(void)
{
    alarm(5);
    int fd[2];
    assert(pipe(fd) == 0);
    assert(dup2(fd[1], STDOUT_FILENO) == STDOUT_FILENO);
    close(fd[0]);
    close(fd[1]);
    assert(setvbuf(stdout, NULL, _IOFBF, BUFSIZ) == 0);
    assert(xiaotai_console_open(NULL) == XIAOTAI_OK);
    sigset_t mask, pending;
    sigemptyset(&mask);
    sigaddset(&mask, SIGPIPE);
    assert(signal(SIGPIPE, SIG_DFL) != SIG_ERR);
    assert(pthread_sigmask(SIG_UNBLOCK, &mask, NULL) == 0);
    broken_flush();
    assert(pthread_sigmask(SIG_BLOCK, &mask, &pending) == 0);
    assert(!sigismember(&pending, SIGPIPE));
    assert(raise(SIGPIPE) == 0);
    broken_flush();
    assert(sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE));
    assert(signal(SIGPIPE, SIG_IGN) != SIG_ERR);
    assert(pthread_sigmask(SIG_UNBLOCK, &mask, NULL) == 0);
    broken_flush();
    return 0;
}
