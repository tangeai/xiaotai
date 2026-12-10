#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    S3_DISPLAY_HEADLESS,
    S3_DISPLAY_LIGHT,
    S3_DISPLAY_FULL,
    S3_DISPLAY_OLED_TEXT,
} starter_s3_display_mode_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t bits_per_pixel;
    uint8_t stripe_rows;
    bool touch;
    uint32_t canvas_pixel_budget;
} starter_s3_display_capabilities_t;

/* LVGL is configured for RGB565. Full touch layout needs the 320x240 content
 * area and a complete canvas. The light view can fit on a 128x64 RGB565 panel. */
static inline starter_s3_display_mode_t starter_s3_display_mode(
    const starter_s3_display_capabilities_t *caps)
{
    if (caps->bits_per_pixel != 16 || caps->width < 128 || caps->height < 64 ||
        caps->stripe_rows == 0 || caps->stripe_rows > caps->height ||
        caps->canvas_pixel_budget < (uint32_t)caps->width * caps->stripe_rows) {
        return S3_DISPLAY_HEADLESS;
    }
    if (caps->touch && caps->width >= 320 && caps->height >= 240 &&
        caps->canvas_pixel_budget >= (uint32_t)caps->width * caps->height) {
        return S3_DISPLAY_FULL;
    }
    return S3_DISPLAY_LIGHT;
}
