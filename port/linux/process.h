// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Process owner only, before threads or file creation. */
int xt_linux_install_signals(void);
bool xt_linux_quit(void);
/* Read one unicast hardware address from sysfs. */
int xt_linux_mac(const char *interface, char out[18]);

#ifdef __cplusplus
}
#endif
