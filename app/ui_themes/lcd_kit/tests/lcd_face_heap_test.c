// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>

#include "lcd_face.h"
#include "xiaotai/port/mem.h"

static unsigned bulk, internal, live, fail_at;
static bool reject_bulk;

void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK) {
        ++bulk;
        if (reject_bulk || bulk == fail_at) return NULL;
    } else {
        assert(kind == XIAOTAI_MEM_INTERNAL);
        ++internal;
        if (fail_at && bulk == fail_at) return NULL;
    }
    void *p = calloc(count, size);
    assert(p);
    ++live;
    return p;
}

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    return __wrap_xiaotai_mem_calloc(kind, 1, size);
}

void __wrap_xiaotai_mem_free(void *p)
{
    if (p) {
        assert(live);
        --live;
        free(p);
    }
}

static unsigned paint(lcd_face_t *face, unsigned now)
{
    static uint8_t pixels[LCD_FACE_WIDTH * LCD_FACE_HEIGHT * 2];
    const xiaotai_ui_draw_target_t target = {
        .pixels = pixels, .width = LCD_FACE_WIDTH, .height = LCD_FACE_HEIGHT,
        .stride = LCD_FACE_WIDTH * 2, .pixel = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
    };
    lcd_face_rect_t regions[LCD_FACE_REGIONS];
    const size_t changed = lcd_face_step(face, now, true, regions);
    assert(changed);
    const bool drawn = lcd_face_paint(face, &target, 0, 0);
    assert(drawn);
    unsigned ink = 0;
    for (size_t i = 0; i < sizeof(pixels); i += 2) ink += pixels[i] || pixels[i + 1];
    return ink;
}

static void replay(bool fallback, unsigned failure)
{
    bulk = internal = 0;
    reject_bulk = fallback;
    fail_at = failure;
    lcd_face_t *face = NULL;
    const xiaotai_err_t err = lcd_face_create(0, &face);
    if (failure) {
        assert(err == XIAOTAI_ERR_NO_MEM && !face && internal == 1);
    } else {
        assert(err == XIAOTAI_OK && face);
        assert(bulk == 4 && internal == (fallback ? 4U : 0U));
        lcd_face_attach(face, 0);
        const unsigned first = paint(face, 0);
        assert(first > 0);
        const unsigned open = paint(face, 1800);
        const unsigned closed = paint(face, 1880);
        const unsigned reopened = paint(face, 2200);
        assert(closed < open && closed < reopened);
        lcd_face_destroy(face);
    }
    assert(!live);
}

int main(void)
{
    replay(false, 0);
    replay(true, 0);
    for (unsigned i = 1; i <= 4; ++i) replay(false, i);
    return 0;
}
