// SPDX-License-Identifier: MIT
#pragma once
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* VENC supplies one Annex B picture across one or more packs. Only a
 * self-contained IDR can restart the receiver after a discontinuity.
 * Return 1 for such a key, 0 for a delta and a negative error for a gap. */
static inline int xt_avc_picture(const uint8_t *data, size_t size)
{
    bool sps=false, pps=false, idr=false, delta=false;
    size_t i=0;
    while (i<size) {
        const size_t start=i;
        while (i<size && !data[i]) ++i;
        if (i-start<2 || i==size || data[i++]!=1 || i==size) return -EPROTO;
        const uint8_t header=data[i++];
        unsigned type=header & 31;
        if ((header & 0x80) || !type || type>=24) return -EPROTO;
        const size_t payload=i;
        while (i+2<size && (data[i] || data[i+1] || data[i+2]!=1)) ++i;
        if (i+2>=size) i=size;
        size_t end=i;
        while (end>payload && !data[end-1]) --end;
        if (end==payload) return -EPROTO;
        if (type==7) sps=true;
        if (type==8) pps=true;
        if (type==5) {
            if (!sps || !pps) return -EPROTO;
            idr=true;
        }
        if (type==1) delta=true;
    }
    if (idr==delta) return -EPROTO;
    return idr?1:0;
}
