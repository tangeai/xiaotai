#ifndef XIAOTAI_DESKTOP_TEXT_H
#define XIAOTAI_DESKTOP_TEXT_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct desktop_text desktop_text_t;

typedef enum {
    DESKTOP_TEXT_ALIGN_LEFT = 0,
    DESKTOP_TEXT_ALIGN_CENTER = 1,
    DESKTOP_TEXT_ALIGN_RIGHT = 2,
} desktop_text_align_t;

desktop_text_t *desktop_text_create(SDL_Renderer *renderer, float scale_px_per_unit);
void desktop_text_destroy(desktop_text_t *ctx);
void desktop_text_set_scale(desktop_text_t *ctx, float scale_px_per_unit);

/* Coordinates (x, y, max_w, max_h, font_size) are in S3 logical units (320x240).
 * Rendered directly to physical output pixels at native Retina/HiDPI density. */
void desktop_text_draw(desktop_text_t *ctx,
                       const char *utf8,
                       float x, float y, float max_w, float max_h,
                       float font_size, uint32_t rgb, uint8_t alpha,
                       desktop_text_align_t align, bool vcenter,
                       bool wrap, bool bold);

#endif
