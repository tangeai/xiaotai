// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "process.h"
#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <sys/prctl.h>
#include <sys/stat.h>
static volatile sig_atomic_t quit;
static void end_process(int sig) { (void)sig; quit=1; }
bool xt_linux_quit(void) { return quit!=0; }
int xt_linux_install_signals(void)
{
    umask(0077);
    if (prctl(PR_SET_DUMPABLE,0)) return -errno;
    if (signal(SIGPIPE,SIG_IGN)==SIG_ERR || signal(SIGINT,end_process)==SIG_ERR ||
        signal(SIGTERM,end_process)==SIG_ERR) return -errno;
    return 0;
}

int xt_linux_mac(const char *interface, char mac[18])
{
    if (!interface || !mac) return -EINVAL;
    for (const char *p = interface; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return -EINVAL;
    char path[128];
    if (!interface[0] || snprintf(path, sizeof(path), "/sys/class/net/%s/address", interface) >= (int)sizeof(path)) return -EINVAL;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -errno;
    FILE *file = fdopen(fd, "r");
    if (!file) {
        int error = errno;
        close(fd);
        return -error;
    }
    unsigned char b[6]; char extra;
    int n = fscanf(file, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx %c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &extra);
    int read_error = ferror(file);
    fclose(file);
    if (read_error) return -EIO;
    if (n != 6 || (b[0] & 1) || !(b[0]|b[1]|b[2]|b[3]|b[4]|b[5])) return -EINVAL;
    snprintf(mac, 18, "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)b[0], (unsigned)b[1], (unsigned)b[2],
             (unsigned)b[3], (unsigned)b[4], (unsigned)b[5]);
    return 0;
}
