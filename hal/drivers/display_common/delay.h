// SPDX-License-Identifier: MIT
#pragma once

// Use the local transaction_t and left/expired budget rules.
static int delay(transaction_t t, uint32_t ms)
{
    int64_t start = xiaotai_time_us();
    for (;;) {
        int64_t us = 1000LL * ms - (xiaotai_time_us() - start);
        if (us <= 0) return expired(t) ? XIAOTAI_ERR_TIMEOUT : 0;
        uint32_t remaining = (us + 999) / 1000;
        if (left(t) <= remaining) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(remaining);
    }
}
