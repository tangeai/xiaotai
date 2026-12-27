// SPDX-License-Identifier: MIT
// Run separately because stdout is redirected to a pipe with no readers.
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
    sigset_t pipes, original_mask, previous_mask, pending;
    sigemptyset(&pipes);
    sigaddset(&pipes, SIGPIPE);
    void (*original_handler)(int) = signal(SIGPIPE, SIG_DFL);
    assert(original_handler != SIG_ERR);
    assert(pthread_sigmask(SIG_UNBLOCK, &pipes, &original_mask) == 0);
    broken_flush();
    assert(pthread_sigmask(SIG_BLOCK, &pipes, &previous_mask) == 0);
    assert(sigismember(&previous_mask, SIGPIPE) == 0);

    assert(raise(SIGPIPE) == 0);
    broken_flush();
    assert(sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 1);
    int signo;
    assert(sigwait(&pipes, &signo) == 0 && signo == SIGPIPE);
    assert(sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 0);

    assert(signal(SIGPIPE, SIG_IGN) == SIG_DFL);
    assert(pthread_sigmask(SIG_UNBLOCK, &pipes, &previous_mask) == 0);
    assert(sigismember(&previous_mask, SIGPIPE) == 1);
    broken_flush();
    /* Some stdio implementations retry buffered bytes on close. Finish that
     * retry here, before restoring the process's original disposition. */
    (void)fclose(stdout);
    assert(sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) == 0);
    assert(signal(SIGPIPE, original_handler) == SIG_IGN);
    assert(pthread_sigmask(SIG_SETMASK, &original_mask, NULL) == 0);
    return 0;
}
