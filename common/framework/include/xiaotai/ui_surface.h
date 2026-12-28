// SPDX-License-Identifier: MIT
#pragma once
/* Pure-value display surface contract between ① UI rendering core and lower
 * scanout / hardware 2D acceleration layers.
 *
 * Strictly pure C11 value types and standard integer headers only: MUST NOT
 * include hal.h, video.h, any port/ header, or any vendor/RTOS SDK header.
 * Lower layers populate xiaotai_ui_surface_t by value and inject opaque ctx
 * and callbacks; optional acceleration callbacks default to NULL so ① falls
 * back to portable software rendering cleanly. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_UI_SURFACE_VERSION 1U

/* Portable status codes for surface callbacks (0 == success, < 0 == error). */
typedef enum {
    XIAOTAI_UI_SURFACE_OK = 0,
    XIAOTAI_UI_SURFACE_ERR_FAIL = -1,
    XIAOTAI_UI_SURFACE_ERR_INVALID_ARG = -2,
    XIAOTAI_UI_SURFACE_ERR_INVALID_STATE = -3,
    XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED = -4,
    XIAOTAI_UI_SURFACE_ERR_BUSY = -5,
    XIAOTAI_UI_SURFACE_ERR_TIMEOUT = -6
} xiaotai_ui_surface_status_t;

/* Pixel layouts supported across color and monochrome targets. Append only. */
typedef enum {
    XIAOTAI_UI_SURFACE_PIXEL_RGB565 = 0, /* 16 bpp, row-major, little-endian (SWAP_BYTES if big-endian wire) */
    XIAOTAI_UI_SURFACE_PIXEL_MONO1,      /* 1 bpp, row-major, MSB-left */
    XIAOTAI_UI_SURFACE_PIXEL_RGB888,     /* 24 bpp, row-major, B-G-R byte order */
    XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB, /* 1 bpp, vertical 8-row pages, LSB-top */
    XIAOTAI_UI_SURFACE_PIXEL_XRGB8888   /* 32 bpp, row-major B-G-R-X, X ignored, 0 or >= 4 * width stride */
} xiaotai_ui_surface_pixel_format_t;

/* Presentation / framebuffer ownership model. Append only. */
typedef enum {
    XIAOTAI_UI_SURFACE_PARTIAL = 0, /* strip / dirty-rect partial buffer pushed via present() */
    XIAOTAI_UI_SURFACE_FULL,        /* renderer-owned full framebuffer pushed via present() */
    XIAOTAI_UI_SURFACE_DIRECT       /* lower-layer-owned single or double scanout framebuffer(s) */
} xiaotai_ui_surface_mode_t;

/* Capability and constraint flags for xiaotai_ui_surface_t.flags. */
enum {
    XIAOTAI_UI_SURFACE_SWAP_BYTES      = 1U << 0, /* RGB565 wire bytes swapped (high byte first) */
    XIAOTAI_UI_SURFACE_DMA_BUFFER      = 1U << 1, /* present() buffer is DMA-read; honour buffer_align */
    XIAOTAI_UI_SURFACE_EVEN_COLS       = 1U << 2, /* dirty rects start on even x, end on odd x */
    XIAOTAI_UI_SURFACE_EVEN_ROWS       = 1U << 3, /* dirty rects start on even y, end on odd y */
    XIAOTAI_UI_SURFACE_DOUBLE_BUFFER   = 1U << 4, /* two scanout framebuffers available */
    XIAOTAI_UI_SURFACE_SLOW_REFRESH    = 1U << 5, /* slow or wear-limited panel */
    XIAOTAI_UI_SURFACE_ROUND           = 1U << 6, /* circular display viewport */
    XIAOTAI_UI_SURFACE_HAS_TOUCH       = 1U << 7, /* pointer/touch input available */
    XIAOTAI_UI_SURFACE_DIMMABLE        = 1U << 8, /* backlight honours 1..99% */
    XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE = 1U << 9, /* hardware explicitly capable of full UI */
    XIAOTAI_UI_SURFACE_FULL_UI_LIMITED = 1U << 10 /* hardware explicitly limited from full UI */
};

/* Rectangle in pixel coordinates. */
typedef struct xiaotai_ui_surface_rect {
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
} xiaotai_ui_surface_rect_t;

/* Pure-value description of a pixel buffer (partial strip, full frame or
 * scanout framebuffer). No vendor handles or allocator types cross here. */
typedef struct xiaotai_ui_surface_buffer {
    void *pixels;          /* base pixel pointer; NULL when absent */
    uint32_t stride_bytes; /* row stride in bytes; 0 means tightly packed for pixel_format */
    uint32_t size_bytes;   /* total capacity of pixels in bytes */
    uint16_t width;        /* buffer width in pixels */
    uint16_t height;       /* buffer height in pixels */
    uint8_t pixel_format;  /* xiaotai_ui_surface_pixel_format_t */
    uint8_t reserved[3];   /* must be zero */
} xiaotai_ui_surface_buffer_t;

/* Presentation, synchronization and backlight callbacks injected by lower
 * layers. Every callback receives xiaotai_ui_surface_t.ctx as its first
 * argument and returns 0 (XIAOTAI_UI_SURFACE_OK) or a negative status code. */
typedef struct xiaotai_ui_surface_ops {
    /* Present dirty rect from src (PARTIAL/FULL) or commit a DIRECT scanout
     * framebuffer (src points to the chosen framebuffer descriptor or NULL
     * when rect identifies the region). Required for display targets. */
    int (*present)(void *ctx, const xiaotai_ui_surface_rect_t *rect,
                   const xiaotai_ui_surface_buffer_t *src);
    /* Optional. Wait until all pending transfers/flips complete (timeout_ms 0:
     * nonblocking poll). NULL when present() is synchronous. */
    int (*flush)(void *ctx, uint32_t timeout_ms);
    /* Optional. Wait for the next vertical sync boundary (timeout_ms 0:
     * nonblocking query). NULL when vsync is unavailable. */
    int (*wait_vsync)(void *ctx, uint32_t timeout_ms);
    /* Optional. Acquire the next writable DIRECT framebuffer index (0 or 1).
     * NULL in PARTIAL/FULL modes. */
    int (*acquire_buffer)(void *ctx, uint8_t *out_index, uint32_t timeout_ms);
    /* Optional. Set backlight brightness 0..100 (0 = off). NULL if fixed. */
    int (*set_backlight)(void *ctx, uint8_t percent);
    /* Version follows the enclosing surface. Zero denotes a rebuilt legacy
     * initializer, otherwise use sizeof(xiaotai_ui_surface_ops_t) in bytes.
     * Rebuild both sides together: accel and ctx follow this embedded table. */
    size_t struct_size;
} xiaotai_ui_surface_ops_t;

/* Optional hardware 2D acceleration callbacks (fill, copy/scale/rotate).
 * Any NULL pointer or XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED return value
 * instructs ① to use portable software rendering transparently. */
typedef struct xiaotai_ui_surface_accel {
    /* Fill dst_rect inside dst with solid color encoded in dst->pixel_format
     * (low 16 bits for RGB565, low 24 bits for RGB888 or XRGB8888, bit 0 for MONO1). */
    int (*fill)(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                const xiaotai_ui_surface_rect_t *dst_rect, uint32_t color);
    /* Blit src_rect from src into dst_rect of dst with optional scaling and
     * clockwise rotation (rotation_qturns: 0=0, 1=90, 2=180, 3=270 deg). */
    int (*blit)(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                const xiaotai_ui_surface_rect_t *src_rect,
                const xiaotai_ui_surface_buffer_t *dst,
                const xiaotai_ui_surface_rect_t *dst_rect,
                uint8_t rotation_qturns);
} xiaotai_ui_surface_accel_t;

/* Pure-value display surface descriptor handed to ① at startup assembly.
 * Caller sets version = XIAOTAI_UI_SURFACE_VERSION and size = sizeof(*s). */
typedef struct xiaotai_ui_surface {
    uint16_t version;                           /* XIAOTAI_UI_SURFACE_VERSION */
    uint16_t size;                              /* sizeof(xiaotai_ui_surface_t) */
    uint16_t phys_width;                        /* native physical panel width in pixels */
    uint16_t phys_height;                       /* native physical panel height in pixels */
    uint16_t width;                             /* logical UI width after rotation */
    uint16_t height;                            /* logical UI height after rotation */
    uint16_t strip_rows;                        /* PARTIAL: max strip height in rows; 0 otherwise */
    uint8_t pixel_format;                       /* xiaotai_ui_surface_pixel_format_t */
    uint8_t mode;                               /* xiaotai_ui_surface_mode_t */
    uint8_t rotation;                           /* 0..3 quarter-turns CW applied by renderer */
    uint8_t buffer_count;                       /* DIRECT: 1 or 2; otherwise 0 */
    uint8_t buffer_align;                       /* required buffer alignment in bytes (0: none) */
    uint8_t reserved;                           /* must be zero */
    uint32_t transfer_pixels;                   /* PARTIAL/FULL: pixels per transfer (0: whole frame) */
    uint32_t flags;                             /* XIAOTAI_UI_SURFACE_* bitmask */
    xiaotai_ui_surface_buffer_t framebuffers[2]; /* DIRECT scanout buffers; zero otherwise */
    xiaotai_ui_surface_ops_t ops;               /* present / flush / wait_vsync / acquire / backlight */
    xiaotai_ui_surface_accel_t accel;           /* optional 2D accel; NULL falls back to software */
    void *ctx;                                  /* opaque lower-layer context passed to ops/accel */
} xiaotai_ui_surface_t;

#if defined(__cplusplus)
#define XIAOTAI_UI_SURFACE_STATIC_ASSERT(cond, msg) static_assert((cond), msg)
#elif defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
#define XIAOTAI_UI_SURFACE_STATIC_ASSERT(cond, msg) _Static_assert((cond), msg)
#endif

#ifdef XIAOTAI_UI_SURFACE_STATIC_ASSERT
XIAOTAI_UI_SURFACE_STATIC_ASSERT(XIAOTAI_UI_SURFACE_VERSION == 1U, "ui surface v1");
XIAOTAI_UI_SURFACE_STATIC_ASSERT(sizeof(xiaotai_ui_surface_rect_t) == 8U, "ui surface rect layout");
XIAOTAI_UI_SURFACE_STATIC_ASSERT(sizeof(xiaotai_ui_surface_buffer_t) <= 32U, "ui surface buffer size");
XIAOTAI_UI_SURFACE_STATIC_ASSERT(sizeof(xiaotai_ui_surface_t) <= UINT16_MAX, "ui surface size fits uint16_t");
#undef XIAOTAI_UI_SURFACE_STATIC_ASSERT
#endif

#ifdef __cplusplus
}
#endif
