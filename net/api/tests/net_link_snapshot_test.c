// SPDX-License-Identifier: MIT
#include <assert.h>
#include <string.h>
#include "xiaotai/net_link.h"

int main(void)
{
    xiaotai_net_link_info_t link;
    memset(&link, 0xa5, sizeof link);
    assert(xiaotai_net_link_snapshot(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_net_link_snapshot(&link) == XIAOTAI_OK);
    assert(!memcmp(&link, (unsigned char[sizeof link]){0}, sizeof link));
    return 0;
}
