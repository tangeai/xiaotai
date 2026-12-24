// SPDX-License-Identifier: MIT
#include "net_platform.h"

const char *net_platform_page(size_t *size)
{
    static const unsigned char page[] = {
#include "setup_bytes.inc"
    };
    if (size)
        *size = sizeof page;
    return (const char *)page;
}
