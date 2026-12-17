// SPDX-License-Identifier: MIT
/* Annex-B NAL unit count (xiaotai/drivers/h264_encoder.h). Plain C11. */
#include "xiaotai/drivers/h264_encoder.h"

enum { NAL_SLICE = 1, NAL_IDR = 5, NAL_SPS = 7, NAL_PPS = 8 };

void xiaotai_h264_scan(const uint8_t *data, size_t size, xiaotai_h264_nals_t *nals)
{
    if (!nals) return;
    *nals = (xiaotai_h264_nals_t){0};
    if (!data) return;
    bool valid = true;
    size_t payload = 0; /* where the previous unit's bytes start; 0: none yet */
    for (size_t i = 0; i + 3U <= size;) {
        if (data[i] || data[i + 1U] || data[i + 2U] != 1U) {
            ++i;
            continue;
        }
        const bool long_code = i > 0U && !data[i - 1U];
        const size_t begin = i - (long_code ? 1U : 0U);
        if (!nals->start_codes && begin) valid = false;   /* bytes before the first unit */
        if (payload && begin <= payload) valid = false;   /* an empty unit */
        ++nals->start_codes;
        nals->long_start_codes += long_code;
        payload = i + 3U;
        if (payload >= size) {
            valid = false;
            break;
        }
        const uint8_t header = data[payload];
        if (header & 0x80U) valid = false;
        switch (header & 0x1fU) {
        case NAL_SPS: ++nals->sps; break;
        case NAL_PPS: ++nals->pps; break;
        case NAL_IDR: ++nals->idr; break;
        case NAL_SLICE: ++nals->slices; break;
        default: ++nals->other; break;
        }
        i = payload;
    }
    nals->valid = valid && nals->start_codes;
}
