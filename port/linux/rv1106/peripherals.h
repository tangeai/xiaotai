// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/av.h"
#include "xiaotai/port/scaler.h"
#include <stdbool.h>

/* Internal ABI of the shared hardware object. Only loaded by its own matching
 * executable. Keep the vendor headers private to av.c and scaler.c. */
typedef struct {
    xt_av_ops_t av;
    int (*begin)(xt_scaler_t **);
    int (*fit)(xt_scaler_t *,const uint32_t *,size_t,unsigned char *,size_t);
    void (*end)(xt_scaler_t *);
} xt_device_ops_t;
typedef int (*xt_get_devices_t)(xt_device_ops_t *ops,size_t bytes);

/* This board supplies the complete v1 table, including fallback scaling
 * when acceleration is disabled. Validate before publishing any callback. */
static inline bool xt_device_complete(const xt_device_ops_t *ops)
{
    if (!ops || !ops->begin || !ops->fit || !ops->end) return false;
    const xt_av_ops_t *av=&ops->av;
    return av->recover && av->open && av->close && av->volume && av->get_volume &&
           av->read && av->write && av->flush && av->video_portrait &&
           av->video_open && av->video && av->video_close && av->nv12 && av->nv12_close;
}
