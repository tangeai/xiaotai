// SPDX-License-Identifier: MIT
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "xt_linux.h"
#include <ctype.h>
#include <errno.h>
#include <signal.h>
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

int xt_linux_mac(const char *interface, char mac[18]) {
    for (const char *p = interface; *p; ++p)
        if (!isalnum((unsigned char)*p) && *p != '_' && *p != '-') return -EINVAL;
    char path[128];
    if (!interface[0] || snprintf(path, sizeof(path), "/sys/class/net/%s/address", interface) >= (int)sizeof(path)) return -EINVAL;
    FILE *file = fopen(path, "r");
    if (!file) return -errno;
    unsigned char b[6]; char extra;
    int n = fscanf(file, "%2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx %c", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &extra);
    int read_error = ferror(file);
    fclose(file);
    if (read_error) return -EIO;
    if (n != 6 || (b[0] & 1) || !(b[0]|b[1]|b[2]|b[3]|b[4]|b[5])) return -EINVAL;
    snprintf(mac, 18, "%02X:%02X:%02X:%02X:%02X:%02X", b[0],b[1],b[2],b[3],b[4],b[5]);
    return 0;
}
