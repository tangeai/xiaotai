// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "chip_suite.h"
#include <assert.h>
#include <stddef.h>

int main(void)
{
    assert(xiaotai_chip_query(XIAOTAI_CHIP_SYSTEM));
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_HASH);
    assert(cap == NULL);
    assert(chip_check_cap(cap, XIAOTAI_CHIP_HASH, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}
