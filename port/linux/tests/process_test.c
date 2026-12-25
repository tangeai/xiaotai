// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../process.h"
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    char value[18] = "retained";
    assert(xt_linux_mac(NULL, value) == -EINVAL);
    assert(xt_linux_mac("lo", NULL) == -EINVAL);
    assert(xt_linux_mac("", value) == -EINVAL);
    assert(xt_linux_mac("../eth0", value) == -EINVAL);
    assert(!strcmp(value, "retained"));
    /* Keep signal handlers, core-dump policy and umask local to the child. */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        assert(!xt_linux_install_signals() && !xt_linux_quit());
        assert(umask(0077) == 0077);
        assert(!raise(SIGPIPE) && !xt_linux_quit());
        assert(!raise(SIGTERM) && xt_linux_quit());
        _exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(!xt_linux_quit());
    puts("process: private mode, signal handling and interface validation passed");
    return 0;
}
