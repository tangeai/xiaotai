// SPDX-License-Identifier: MIT
#include "net_platform.h"
#include "trace_internal.h"

/* Receive sites are instrumented directly, without linker interposition. */
xiaotai_err_t net_platform_trace_install(void)
{
#if XIAOTAI_NET_PATH_TRACE
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
