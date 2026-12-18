// SPDX-License-Identifier: MIT
#include "status_panel_cjk.h"

#include <stddef.h>

#if defined(XIAOTAI_STATUS_PANEL_CJK) && XIAOTAI_STATUS_PANEL_CJK
const uint8_t *status_panel_cjk_glyph(uint32_t code)
{
    if (code > 0xffffU) return NULL;
    size_t lo = 0, hi = status_panel_cjk_count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        if (status_panel_cjk_codes[mid] < code) lo = mid + 1U;
        else hi = mid;
    }
    return lo < status_panel_cjk_count && status_panel_cjk_codes[lo] == code ? status_panel_cjk_bitmaps[lo] : NULL;
}

bool status_panel_cjk_present(void)
{
    return true;
}
#else
const uint8_t *status_panel_cjk_glyph(uint32_t code)
{
    (void)code;
    return NULL;
}

bool status_panel_cjk_present(void)
{
    return false;
}
#endif
