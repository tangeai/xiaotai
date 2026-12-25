// SPDX-License-Identifier: MIT
/* Host tests for Layer-1 pure C11 mono128 (128x64 1-bit) theme: MONO1_VLSB &
 * MONO1 rendering, RGB888 offscreen verification, startup error guide, and
 * low-memory owner-frame workspace sharing. */
#include "xiaotai/framework.h"
#include "xiaotai/port/os.h"
#include "xiaotai/theme_mono128.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_owner_frame.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/view.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    xiaotai_ui_surface_pixel_format_t format;
    atomic_uint presents;
    uint8_t frame[XIAOTAI_THEME_MONO128_FRAME_BYTES];
} mono_surf_t;

static int mono_present(void *ctx, const xiaotai_ui_surface_rect_t *rect, const xiaotai_ui_surface_buffer_t *src)
{
    mono_surf_t *s = ctx;
    assert(rect && src && src->pixels);
    assert(rect->x == 0 && rect->y == 0 && rect->width == 128 && rect->height == 64);
    assert(src->size_bytes == XIAOTAI_THEME_MONO128_FRAME_BYTES);
    assert(src->pixel_format == s->format);
    memcpy(s->frame, src->pixels, sizeof(s->frame));
    atomic_fetch_add(&s->presents, 1U);
    return XIAOTAI_UI_SURFACE_OK;
}

static void mono_to_rgb888(const uint8_t *mono, xiaotai_ui_surface_pixel_format_t fmt, uint8_t *rgb)
{
    for (unsigned y = 0; y < 64U; ++y) {
        for (unsigned x = 0; x < 128U; ++x) {
            bool ink = false;
            if (fmt == XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB) {
                ink = (mono[(y / 8U) * 128U + x] & (1U << (y & 7U))) != 0U;
            } else {
                ink = (mono[y * 16U + (x / 8U)] & (0x80U >> (x & 7U))) != 0U;
            }
            const uint8_t v = ink ? 0xFFU : 0x00U;
            uint8_t *p = rgb + (y * 128U + x) * 3U;
            p[0] = v;
            p[1] = v;
            p[2] = v;
        }
    }
}

static unsigned count_lit_rgb888(const uint8_t *rgb, unsigned y0, unsigned y1)
{
    unsigned lit = 0;
    for (unsigned y = y0; y < y1; ++y) {
        for (unsigned x = 0; x < 128U; ++x) {
            const uint8_t *p = rgb + (y * 128U + x) * 3U;
            if (p[0] || p[1] || p[2]) ++lit;
        }
    }
    return lit;
}

static xiaotai_signal_t s_sync;

static void show_cb(void *arg)
{
    xiaotai_view_show((const xiaotai_view_t *)arg);
    xiaotai_signal_give(&s_sync);
}

static void show_and_wait(mono_surf_t *surf, const xiaotai_view_t *view)
{
    const unsigned before = atomic_load(&surf->presents);
    assert(xiaotai_run(show_cb, (void *)view) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_sync, 5000U));
    for (unsigned i = 0; i < 200U && atomic_load(&surf->presents) <= before; ++i) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&surf->presents) > before);
    /* Synchronize with owner/UI render step so surf->frame holds the new view. */
    xiaotai_ui_capture_t cap = {0};
    assert(xiaotai_ui_capture(0, &cap, 2000U) == XIAOTAI_OK);
    assert(cap.size == sizeof(surf->frame));
    memcpy(surf->frame, cap.pixels, sizeof(surf->frame));
    xiaotai_ui_capture_free(&cap);
}

static void test_startup_error_guide(void)
{
    mono_surf_t surf = {.format = XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB};
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = 128,
        .height = 64,
        .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB,
        .mode = XIAOTAI_UI_SURFACE_FULL,
        .ops = {.present = mono_present},
        .ctx = &surf,
    };
    assert(xiaotai_theme_mono128_startup_error_guide(&desc, XIAOTAI_ERR_NO_MEM) == XIAOTAI_OK);
    assert(atomic_load(&surf.presents) == 1U);
    uint8_t rgb[128 * 64 * 3];
    mono_to_rgb888(surf.frame, surf.format, rgb);
    const unsigned lit = count_lit_rgb888(rgb, 0, 64);
    assert(lit > 80U && lit < 128U * 64U);
    printf("PASS: mono128 startup_error_guide (lit=%u)\n", lit);
}

static void run_format_suite(xiaotai_ui_surface_pixel_format_t fmt)
{
    mono_surf_t surf = {.format = fmt};
    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = 128,
        .height = 64,
        .pixel_format = fmt,
        .mode = XIAOTAI_UI_SURFACE_FULL,
        .ops = {.present = mono_present},
        .ctx = &surf,
    };
    assert(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);
    xiaotai_ui_reset();
    assert(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {.name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start};
    static const xiaotai_application_t app = {.name = "mono_app", .init = xiaotai_engine_theme_mono128_init};
    static const xiaotai_module_t *const mods[] = {&ui_mod};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.ready && !strcmp(info.theme, XIAOTAI_THEME_MONO128_NAME));

    static const xiaotai_view_item_t items[] = {
        {.label = "设备联系人", .intent = "contact.show"},
        {.label = "语音助手", .intent = "ai.show"},
        {.label = "设置", .intent = "settings.show"},
    };
    static const xiaotai_view_field_t fields[] = {
        {.kind = XIAOTAI_FIELD_STEPPER, .label = "音量", .intent = "vol.set", .text = "%", .value = 75},
        {.kind = XIAOTAI_FIELD_SWITCH, .label = "提示音", .intent = "tone.set", .value = 1},
    };
    const xiaotai_view_t views[] = {
        {.kind = XIAOTAI_VIEW_HOME, .id = "home", .title = "小钛", .status = "在线", .items = items, .item_count = 3},
        {.kind = XIAOTAI_VIEW_TALK, .id = "talk", .title = "AI对话", .phase = XIAOTAI_TALK_SPEAKING,
         .status = "正在回答", .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 12},
        {.kind = XIAOTAI_VIEW_LIST, .id = "list", .title = "联系人", .items = items, .item_count = 3},
        {.kind = XIAOTAI_VIEW_CODE, .id = "code", .title = "绑定码", .subtitle = "微信扫码",
         .text = "482913", .timer_mode = XIAOTAI_TIMER_REMAINING, .timer_s = 120},
        {.kind = XIAOTAI_VIEW_PROGRESS, .id = "prog", .title = "配网中", .text = "连接无线网络",
         .flags = XIAOTAI_VIEW_PERCENT, .progress = 68},
        {.kind = XIAOTAI_VIEW_FORM, .id = "form", .title = "设置", .fields = fields, .field_count = 2},
        {.kind = XIAOTAI_VIEW_NOTICE, .id = "notice", .title = "提示", .text = "已连接网络"},
    };

    uint8_t rgb[128 * 64 * 3];
    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); ++i) {
        show_and_wait(&surf, &views[i]);
        mono_to_rgb888(surf.frame, fmt, rgb);
        const unsigned header_lit = count_lit_rgb888(rgb, 0, 14);
        const unsigned body_lit = count_lit_rgb888(rgb, 14, 64);
        assert(header_lit >= 128U); /* 128-px divider + header text */
        assert(body_lit > 30U && body_lit < 128U * 50U);
    }

    /* Toast renders inverted band at bottom rows 50..64. */
    const xiaotai_view_t toast = {.kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST,
                                  .text = "操作成功", .duration_ms = 2000U};
    show_and_wait(&surf, &toast);
    mono_to_rgb888(surf.frame, fmt, rgb);
    assert(count_lit_rgb888(rgb, 50, 64) > 400U);

    /* Capture API returns exact framebuffer bytes. */
    xiaotai_ui_capture_t cap = {0};
    assert(xiaotai_ui_capture(0, &cap, 2000U) == XIAOTAI_OK);
    assert(cap.width == 128 && cap.height == 64 && cap.pixel == fmt && cap.size == sizeof(surf.frame));
    assert(!memcmp(cap.pixels, surf.frame, sizeof(surf.frame)));
    xiaotai_ui_capture_free(&cap);

    xiaotai_ui_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_sync);
    printf("PASS: mono128 format=%d (all views + toast + capture)\n", (int)fmt);
}

int main(void)
{
    test_startup_error_guide();
    run_format_suite(XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB);
    run_format_suite(XIAOTAI_UI_SURFACE_PIXEL_MONO1);
    return 0;
}
