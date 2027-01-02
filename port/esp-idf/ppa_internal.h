// SPDX-License-Identifier: MIT
#pragma once
/* Private backend contract between hal/src/live_display.c (L5) and
 * port/esp-idf/ppa_idf.c (L7) for hardware RGB565 scale/rotate/fill acceleration.
 * Uses only standard C types and xiaotai/port/err.h so L7 never depends on L5. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

/* Fit into a complete, independently detachable packed destination.
 * Reversed axes put an odd spare pixel at the native leading edge. */
typedef struct {
    uint16_t background;
    bool reverse_x, reverse_y;
    int64_t in_copy_us, hw_us;
} xt_ppa_fit_t;

typedef struct {
    const uint8_t *src;
    uint32_t src_stride_bytes; /* must be even (>= src_x * 2 + src_w * 2) */
    uint16_t src_pic_w;        /* source buffer width in pixels (stride / 2) */
    uint16_t src_pic_h;        /* source buffer height in pixels */
    uint16_t src_x;
    uint16_t src_y;
    uint16_t src_w;
    uint16_t src_h;
    bool src_swap_bytes;

    uint8_t *dst;              /* must be cache-line aligned */
    uint32_t dst_capacity;     /* allocated bytes, cache-line aligned */
    uint16_t dst_pic_w;        /* destination buffer width in pixels */
    uint16_t dst_pic_h;        /* destination buffer height in pixels */
    uint16_t dst_x;
    uint16_t dst_y;
    uint16_t dst_w;            /* target scaled width in destination pixels */
    uint16_t dst_h;            /* target scaled height in destination pixels */

    uint8_t ccw_qturns;        /* 0=0 deg, 1=90 CCW, 2=180, 3=270 CCW */
    bool flush_dst_before;     /* flush CPU-dirty dst window C2M before DMA2D M2C invalidate */
    bool require_exact_dst;    /* return NOT_SUPPORTED if 1/16 quantized output != dst_w/dst_h */
    bool clear_uncovered_dst;  /* fill quantized right/bottom uncovered bands inside dst rect black */
    uint16_t *actual_out_w;    /* optional out: actual quantized width written by SRM */
    uint16_t *actual_out_h;    /* optional out: actual quantized height written by SRM */
    /* Optional exclusive allocation. Only a direct DMA still in flight on
     * return clears *dst_owner and transfers ownership to the backend.
     * The owner pointer itself is never retained. NULL always stages. */
    uint8_t **dst_owner;
    xt_ppa_fit_t *fit; /* optional, synchronous input and timing output */
} xt_ppa_srm_rgb565_t;

xiaotai_err_t xt_ppa_prewarm(void);
xiaotai_err_t xt_ppa_srm_rgb565(const xt_ppa_srm_rgb565_t *op);
xiaotai_err_t xt_ppa_fill_rgb565(uint8_t *dst, uint32_t dst_capacity,
                                 uint16_t pic_w, uint16_t pic_h,
                                 uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                 uint16_t color_rgb565);

#ifdef XIAOTAI_PPA_TEST
void xt_ppa_test_reset(void);
unsigned xt_ppa_test_lock_timeouts(void);
#endif
