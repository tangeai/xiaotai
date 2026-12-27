// SPDX-License-Identifier: MIT
/* API-only builds without the network engine. */
#include "xiaotai/net_link.h"
#include <string.h>

#if defined(XIAOTAI_API_WITHOUT_NET) && XIAOTAI_API_WITHOUT_NET
xiaotai_err_t xiaotai_net_link_snapshot(xiaotai_net_link_info_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    memset(out, 0, sizeof *out);
    return XIAOTAI_OK;
}
#endif
