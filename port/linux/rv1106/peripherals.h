// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/av.h"
#include "xiaotai/port/scaler.h"

/* Internal ABI of the shared hardware object. Only loaded by its own matching
 * executable. Keep the vendor headers private to av.c and scaler.c. */
typedef struct {
    xt_av_ops_t av;
    int (*begin)(xt_scaler_t **);
    int (*fit)(xt_scaler_t *,const uint32_t *,size_t,unsigned char *,size_t);
    void (*end)(xt_scaler_t *);
} xt_device_ops_t;
typedef int (*xt_get_devices_t)(xt_device_ops_t *ops,size_t bytes);
