// SPDX-License-Identifier: MIT
#pragma once
#include <stdlib.h>

/* Shared trust bundle for the encrypted transports. Do not downgrade on error. */
static inline const char *xt_ca_path(void)
{
    const char *path = getenv("XIAOTAI_CA_FILE");
    return path && *path ? path : "/userdata/luckfox-tirtc/current/config/trust/cacert.pem";
}
