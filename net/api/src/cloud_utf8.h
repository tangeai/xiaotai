// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

static inline bool cloud_utf8(const char *text)
{
    const unsigned char *p = (const unsigned char *)text;
    while (*p) {
        unsigned c = *p++;
        if (c < 128)
            continue;
        if (c < 194 || c > 244 || (c == 224 && *p < 160) || (c == 237 && *p >= 160) || (c == 240 && *p < 144) ||
            (c == 244 && *p >= 144))
            return false;
        for (unsigned n = c < 224 ? 1 : c < 240 ? 2 : 3; n; n--)
            if ((*p++ & 192) != 128)
                return false;
    }
    return true;
}
