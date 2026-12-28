// SPDX-License-Identifier: MIT
#pragma once
/* Single-display FRAME fixture. Encode each text byte as a vertical column
 * so captures follow the actual scene without a font or graphics library. */
#include "xiaotai/ui_theme.h"
#include <string.h>

typedef struct {
    const xiaotai_ui_host_t *host;
    uint8_t pixels[8][128];
    uint16_t first, count;
    uint8_t layer;
} frame_fixture_t;

static int frame_match(const xiaotai_ui_surface_t *d)
{
    return d && d->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB &&
           d->width == 128 && d->height == 64 ? 100 : 0;
}

static xiaotai_err_t frame_start(const xiaotai_ui_host_t *host, void **out)
{
    static frame_fixture_t fixture;
    fixture = (frame_fixture_t){.host = host};
    *out = &fixture;
    return XIAOTAI_OK;
}

static void frame_row(uint8_t *row, const char *text)
{
    if (!text) return;
    for (size_t i = 0; i < 63 && text[i]; ++i)
        row[1 + 2 * i] = row[2 + 2 * i] = (uint8_t)text[i];
}

static void frame_render(void *state, const xiaotai_ui_scene_t *scene)
{
    frame_fixture_t *f = state;
    const xiaotai_ui_layer_t *top = scene->overlay.present ? &scene->overlay : &scene->page;
    const xiaotai_view_t *v = &top->view;
    f->layer = scene->overlay.present ? XIAOTAI_LAYER_OVERLAY : XIAOTAI_LAYER_PAGE;
    memset(f->pixels, 0, sizeof(f->pixels));
    frame_row(f->pixels[0], v->id);
    frame_row(f->pixels[1], v->title);
    frame_row(f->pixels[2], v->status);
    frame_row(f->pixels[3], v->text);
    /* A three-row viewport follows keyboard focus. The core supplies the
     * corresponding labels and intents when the test requests controls. */
    f->first = top->focus_kind == XIAOTAI_UI_FOCUS_ITEM && top->focus > 2 ? top->focus - 2 : 0;
    f->count = 0;
    while (f->count < 3 && f->first + f->count < v->item_count) {
        const unsigned index = f->first + f->count;
        uint8_t *row = f->pixels[4 + f->count++];
        frame_row(row, v->items[index].label);
        if (top->focus_kind == XIAOTAI_UI_FOCUS_ITEM && index == top->focus) row[127] = 0xff;
    }
    /* Registered one-bit pictures use MSB-first rows, while the capture
     * surface takes vertical bytes. Keep the actual QR modules intact. */
    const xiaotai_ui_image_t *image = v->image ? xiaotai_ui_image_find(v->image) : NULL;
    if (image && image->data && image->format == XIAOTAI_IMAGE_MONO1 &&
        image->width <= 128 && image->height <= 64 && image->size >= (image->width + 7U) / 8U * image->height) {
        const size_t stride = (image->width + 7U) / 8U;
        for (unsigned y = 0; y < image->height; ++y) {
            for (unsigned x = 0; x < image->width; ++x) {
                uint8_t *column = &f->pixels[y / 8][x];
                const uint8_t bit = 1U << (y % 8);
                if (image->data[y * stride + x / 8] & (0x80U >> (x % 8))) *column |= bit;
                else *column &= ~bit;
            }
        }
    }
    if (scene->toast.present) frame_row(f->pixels[7], scene->toast.view.text);
    (void)xiaotai_ui_host_present(f->host, &f->pixels[0][0], sizeof(f->pixels));
}

static size_t frame_controls(void *state, xiaotai_ui_control_t *out, size_t capacity)
{
    const frame_fixture_t *f = state;
    for (size_t i = 0; out && i < f->count && i < capacity; ++i) {
        out[i] = (xiaotai_ui_control_t){.layer = f->layer, .element = XIAOTAI_UI_ELEMENT_ITEM,
            .index = f->first + i, .y = 32 + 8 * i, .width = 128, .height = 8};
    }
    return f->count;
}

static xiaotai_err_t frame_theme_init(void)
{
    static const xiaotai_theme_t theme = {
        .name = "test_frame", .backend = XIAOTAI_UI_BACKEND_FRAME, .match = frame_match,
        .start = frame_start, .render = frame_render, .controls = frame_controls,
        .stack_bytes = XIAOTAI_UI_OWNER_THEME_STACK_BYTES,
    };
    return xiaotai_ui_theme_register(&theme);
}
