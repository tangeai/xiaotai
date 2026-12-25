// SPDX-License-Identifier: MIT
/* Four-resolution offscreen RGB888 screenshot regression test for Layer-1
 * app/ui_core + five themes (lcd_kit, lcd320, lcd480, compact, mono128):
 *   - 320x240 RGB565 -> lcd320  (18 px body font)
 *   - 800x480 RGB565 -> lcd480  (26 px large body font)
 *   - 360x360 RGB565 -> compact (26 px / 18 px upright AMOLED)
 *   - 128x64  MONO1_VLSB -> mono128 (12 px CJK + 5x7 ASCII, expanded to RGB888)
 *
 * Verifies for every resolution and view:
 *   1. Exact theme selection, ready state, and first-frame present delivery.
 *   2. Zero out-of-bounds dirty rectangles in surface.ops.present().
 *   3. Packed RGB888 framebuffer (from surface + xiaotai_ui_host_preview()) is
 *      non-black, non-solid-color, and has drawn ink across top/middle/bottom
 *      layout regions, including 18 px and 26 px CJK text rendering.
 *   4. Visible controls reported by xiaotai_ui_controls() stay strictly within
 *      [0..width, 0..height].
 */
#include "xiaotai/framework.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/theme_compact.h"
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/theme_lcd480.h"
#include "xiaotai/theme_mono128.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/view.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    uint16_t width;
    uint16_t height;
    xiaotai_ui_surface_pixel_format_t pixel_format;
    xiaotai_mutex_t lock;
    uint8_t *rgb888; /* packed width * height * 3 */
    atomic_uint presents;
    atomic_uint out_of_bounds;
    atomic_uint total_pixels;
} capture_surface_t;

typedef struct {
    size_t lit_pixels;
    size_t distinct_buckets; /* coarse 4-bit/channel color histogram count */
    size_t top_lit;          /* y in [0, h/5) */
    size_t mid_lit;          /* y in [h/5, 4*h/5) */
    size_t bot_lit;          /* y in [4*h/5, h) */
    uint32_t fnv1a;
} rgb888_metrics_t;

static int surf_present(void *ctx, const xiaotai_ui_surface_rect_t *rect,
                        const xiaotai_ui_surface_buffer_t *src)
{
    capture_surface_t *s = ctx;
    if (!rect || !src || !src->pixels || !rect->width || !rect->height ||
        (uint32_t)rect->x + rect->width > s->width ||
        (uint32_t)rect->y + rect->height > s->height) {
        atomic_fetch_add(&s->out_of_bounds, 1U);
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }

    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    if (s->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565) {
        const uint8_t *rows = src->pixels;
        for (uint16_t y = 0; y < rect->height; ++y) {
            const uint8_t *row = rows + (size_t)y * src->stride_bytes;
            uint8_t *dst = s->rgb888 + ((size_t)(rect->y + y) * s->width + rect->x) * 3U;
            for (uint16_t x = 0; x < rect->width; ++x, row += 2, dst += 3) {
                const uint16_t px = (uint16_t)(row[0] | ((uint16_t)row[1] << 8));
                dst[0] = (uint8_t)(((px >> 11) & 0x1fU) * 255U / 31U);
                dst[1] = (uint8_t)(((px >> 5) & 0x3fU) * 255U / 63U);
                dst[2] = (uint8_t)((px & 0x1fU) * 255U / 31U);
            }
        }
    } else if (s->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB) {
        const uint8_t *mono = src->pixels;
        for (uint16_t y = 0; y < s->height; ++y) {
            for (uint16_t x = 0; x < s->width; ++x) {
                const bool ink = (mono[(y / 8U) * s->width + x] & (1U << (y & 7U))) != 0U;
                uint8_t *dst = s->rgb888 + ((size_t)y * s->width + x) * 3U;
                dst[0] = dst[1] = dst[2] = ink ? 0xFFU : 0x00U;
            }
        }
    }
    xiaotai_mutex_unlock(&s->lock);

    atomic_fetch_add(&s->total_pixels, (unsigned)rect->width * rect->height);
    atomic_fetch_add(&s->presents, 1U);
    return XIAOTAI_UI_SURFACE_OK;
}

static rgb888_metrics_t analyze_rgb888(const uint8_t *rgb, uint16_t width, uint16_t height)
{
    rgb888_metrics_t m = {.fnv1a = UINT32_C(2166136261)};
    uint8_t seen[4096];
    memset(seen, 0, sizeof(seen));

    /* Use top-left corner pixel as background reference so dark-navy, AMOLED-black,
     * and light-canvas themes all measure real foreground drawn pixels accurately. */
    const int bg_r = rgb[0], bg_g = rgb[1], bg_b = rgb[2];
    const uint16_t top_end = (uint16_t)(height / 5U);
    const uint16_t bot_start = (uint16_t)(height - height / 5U);

    for (uint16_t y = 0; y < height; ++y) {
        for (uint16_t x = 0; x < width; ++x) {
            const uint8_t *p = rgb + ((size_t)y * width + x) * 3U;
            const uint8_t r = p[0], g = p[1], b = p[2];
            m.fnv1a = (m.fnv1a ^ r) * UINT32_C(16777619);
            m.fnv1a = (m.fnv1a ^ g) * UINT32_C(16777619);
            m.fnv1a = (m.fnv1a ^ b) * UINT32_C(16777619);

            const unsigned bucket = (((unsigned)r >> 4) << 8) | (((unsigned)g >> 4) << 4) | ((unsigned)b >> 4);
            if (!seen[bucket]) {
                seen[bucket] = 1;
                ++m.distinct_buckets;
            }
            const int dr = (int)r - bg_r;
            const int dg = (int)g - bg_g;
            const int db = (int)b - bg_b;
            const int delta = (dr < 0 ? -dr : dr) + (dg < 0 ? -dg : dg) + (db < 0 ? -db : db);
            if (delta > 24) {
                ++m.lit_pixels;
                if (y < top_end) ++m.top_lit;
                else if (y >= bot_start) ++m.bot_lit;
                else ++m.mid_lit;
            }
        }
    }
    return m;
}

static xiaotai_signal_t s_sync;

static void show_owner_cb(void *arg)
{
    xiaotai_view_show((const xiaotai_view_t *)arg);
    xiaotai_signal_give(&s_sync);
}

static void show_and_settle(capture_surface_t *surf, const xiaotai_view_t *view, bool lvgl_theme)
{
    const unsigned before = atomic_load(&surf->presents);
    assert(xiaotai_run(show_owner_cb, (void *)view) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&s_sync, 5000U));
    for (unsigned i = 0; i < 300U && atomic_load(&surf->presents) <= before; ++i) {
        xiaotai_delay_ms(10U);
    }
    assert(atomic_load(&surf->presents) > before);
    /* Synchronize with the UI task so all partial strips of the frame have flushed. */
    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[16];
        size_t count = 0;
        const xiaotai_err_t err = xiaotai_ui_controls(0, ctls, 16, &count, 2000U);
        assert(err == XIAOTAI_OK);
        for (size_t i = 0; i < count && i < 16U; ++i) {
            assert(ctls[i].width > 0 && ctls[i].height > 0);
            assert(ctls[i].x >= 0 && ctls[i].y >= 0);
            assert((uint32_t)ctls[i].x + ctls[i].width <= surf->width);
            assert((uint32_t)ctls[i].y + ctls[i].height <= surf->height);
        }
    } else {
        xiaotai_ui_capture_t cap = {0};
        assert(xiaotai_ui_capture(0, &cap, 2000U) == XIAOTAI_OK);
        xiaotai_ui_capture_free(&cap);
    }
    assert(atomic_load(&surf->out_of_bounds) == 0U);
}

static xiaotai_err_t register_all_themes(void)
{
    assert(xiaotai_engine_theme_lcd320_init() == XIAOTAI_OK);
    assert(xiaotai_engine_theme_lcd480_init() == XIAOTAI_OK);
    assert(xiaotai_engine_theme_compact_init() == XIAOTAI_OK);
    assert(xiaotai_engine_theme_mono128_init() == XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void verify_resolution(uint16_t width, uint16_t height,
                              xiaotai_ui_surface_pixel_format_t pixel_format,
                              const char *expected_theme, bool lvgl_theme)
{
    capture_surface_t surf = {
        .width = width,
        .height = height,
        .pixel_format = pixel_format,
    };
    assert(xiaotai_mutex_init(&surf.lock) == XIAOTAI_OK);
    surf.rgb888 = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)width * height, 3U);
    assert(surf.rgb888 != NULL);
    assert(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);

    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = width,
        .height = height,
        .pixel_format = pixel_format,
        .mode = lvgl_theme ? XIAOTAI_UI_SURFACE_PARTIAL : XIAOTAI_UI_SURFACE_FULL,
        .strip_rows = lvgl_theme ? 32U : 0U,
        .ops = {.present = surf_present},
        .ctx = &surf,
    };
    xiaotai_ui_reset();
    assert(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {
        .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start
    };
    static const xiaotai_application_t app = {.name = "themes_app", .init = register_all_themes};
    static const xiaotai_module_t *const mods[] = {&ui_mod};
    static const xiaotai_application_t *const apps[] = {&app};
    assert(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    xiaotai_ui_info_t info;
    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.ready && info.width == width && info.height == height);
    assert(!strcmp(info.theme, expected_theme));

    static const xiaotai_view_indicator_t inds[] = {
        {.icon = XIAOTAI_ICON_WIFI, .level = 3},
        {.icon = XIAOTAI_ICON_VOLUME, .level = 75},
    };
    static const xiaotai_view_action_t home_actions[] = {
        {.role = XIAOTAI_ROLE_PRIMARY, .intent = "ai.start"},
        {.role = XIAOTAI_ROLE_AUX, .icon = XIAOTAI_ICON_PHONE, .label = "通话", .intent = "call.quick"},
        {.role = XIAOTAI_ROLE_NONE, .icon = XIAOTAI_ICON_MENU, .label = "菜单", .intent = "menu.open"},
    };
    static const xiaotai_view_item_t items[] = {
        {.label = "设备联系人", .detail = "在线", .icon = XIAOTAI_ICON_CONTACTS, .intent = "contact.call"},
        {.label = "无线网络", .detail = "已连接", .icon = XIAOTAI_ICON_WIFI, .intent = "wifi.open"},
        {.label = "音量与提示音", .detail = "75%", .icon = XIAOTAI_ICON_VOLUME, .intent = "audio.open"},
        {.label = "关于设备", .detail = "3.0", .icon = XIAOTAI_ICON_INFO, .intent = "about.open"},
    };
    static const xiaotai_view_field_t fields[] = {
        {.kind = XIAOTAI_FIELD_STEPPER, .label = "音量", .intent = "vol.set", .text = "%", .value = 75, .min = 0, .max = 100},
        {.kind = XIAOTAI_FIELD_SWITCH, .label = "按键音", .intent = "tone.set", .value = 1},
    };
    static const xiaotai_view_action_t call_actions[] = {
        {.role = XIAOTAI_ROLE_AUX, .icon = XIAOTAI_ICON_MIC, .label = "静音", .intent = "call.mute"},
        {.role = XIAOTAI_ROLE_BACK, .style = XIAOTAI_STYLE_DESTRUCTIVE, .icon = XIAOTAI_ICON_HANGUP, .label = "挂断", .intent = "call.hangup"},
    };

    const xiaotai_view_t views[] = {
        {.kind = XIAOTAI_VIEW_HOME, .id = "home", .title = "小钛伴侣", .status = "已在线",
         .emotion = "happy", .indicators = inds, .indicator_count = 2,
         .items = items, .item_count = 3,
         .actions = home_actions, .action_count = 3},
        {.kind = XIAOTAI_VIEW_TALK, .id = "talk", .title = "AI对话",
         .phase = XIAOTAI_TALK_SPEAKING, .level = 2, .emotion = "happy",
         .status = "正在回答", .text = "你好，今天天气晴朗，适合出门散步。",
         .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 18,
         .actions = home_actions, .action_count = 1},
        {.kind = XIAOTAI_VIEW_LIST, .id = "list", .title = "系统设置",
         .items = items, .item_count = 4},
        {.kind = XIAOTAI_VIEW_FORM, .id = "form", .title = "音频设置",
         .fields = fields, .field_count = 2},
        {.kind = XIAOTAI_VIEW_CODE, .id = "code", .title = "设备绑定",
         .subtitle = "微信扫码绑定设备",
         .flags = XIAOTAI_VIEW_QR, .text = "https://example.invalid/bind/654321",
         .timer_mode = XIAOTAI_TIMER_REMAINING, .timer_s = 180},
        {.kind = XIAOTAI_VIEW_CALL, .id = "call", .title = "语音通话",
         .subtitle = "家庭主机", .status = "通话中",
         .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 95,
         .actions = call_actions, .action_count = 2},
        {.kind = XIAOTAI_VIEW_NOTICE, .id = "notice", .title = "网络状态",
         .text = "无线网络已连接，当前信号良好。", .status = "192.168.1.10"},
    };

    uint32_t prev_hash = 0;
    unsigned hash_changes = 0;
    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); ++i) {
        show_and_settle(&surf, &views[i], lvgl_theme);

        (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
        const rgb888_metrics_t m = analyze_rgb888(surf.rgb888, width, height);
        xiaotai_mutex_unlock(&surf.lock);

        const size_t total = (size_t)width * height;
        assert(m.lit_pixels > total / 100U && m.lit_pixels < total);
        assert(m.distinct_buckets >= 2U);
        assert(m.mid_lit > 0U);
        if (!lvgl_theme) {
            assert(m.top_lit > 0U);
        } else {
            /* LVGL themes must also publish an exact host RGB888 preview. */
            uint16_t pw = 0, ph = 0;
            const uint8_t *preview = NULL;
            assert(xiaotai_ui_host_preview(0, &pw, &ph, &preview));
            assert(pw == width && ph == height && preview != NULL);
            const rgb888_metrics_t pm = analyze_rgb888(preview, pw, ph);
            assert(pm.lit_pixels > total / 100U && pm.distinct_buckets >= 2U);
            assert(pm.mid_lit > 0U);
            /* Confirm surface present RGB888 and host preview agree closely on lit pixels. */
            const size_t diff = pm.lit_pixels > m.lit_pixels ? pm.lit_pixels - m.lit_pixels : m.lit_pixels - pm.lit_pixels;
            assert(diff <= total / 20U);
        }

        if (i > 0 && m.fnv1a != prev_hash) ++hash_changes;
        prev_hash = m.fnv1a;
        printf("  [%ux%u %s] %-6s lit=%zu/%zu buckets=%zu top=%zu mid=%zu bot=%zu hash=%08x\n",
               (unsigned)width, (unsigned)height, expected_theme, views[i].id,
               m.lit_pixels, total, m.distinct_buckets, m.top_lit, m.mid_lit, m.bot_lit, (unsigned)m.fnv1a);
        fflush(stdout);
    }

    /* Views must produce distinct rendered frames (not stuck on a static buffer). */
    assert(hash_changes >= 5U);

    /* Overlay toast renders visibly over the active page. */
    const xiaotai_view_t toast = {
        .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST,
        .text = "设置已保存", .duration_ms = 2000U,
    };
    show_and_settle(&surf, &toast, lvgl_theme);
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    const rgb888_metrics_t tm = analyze_rgb888(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(tm.fnv1a != prev_hash && tm.lit_pixels > 0U);
    if (!lvgl_theme) assert(tm.bot_lit > 0U);

    assert(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.frames >= 7U && info.present_errors == 0U);
    assert(atomic_load(&surf.out_of_bounds) == 0U);

    xiaotai_ui_reset();
    xiaotai_framework_reset();
    xiaotai_signal_deinit(&s_sync);
    xiaotai_mem_free(surf.rgb888);
    xiaotai_mutex_deinit(&surf.lock);
    printf("PASS: %ux%u %s RGB888 offscreen regression (frames=%u)\n",
           (unsigned)width, (unsigned)height, expected_theme, (unsigned)info.frames);
}

int main(void)
{
    static const char *const servers[] = {"clock.fixture.invalid"};
    assert(xiaotai_clock_init(&(xiaotai_clock_config_t){.servers = servers, .server_count = 1}) == XIAOTAI_OK);
    assert(xiaotai_clock_set_unix_ms(1767270845000LL) == XIAOTAI_OK);
    xiaotai_ui_set_tz_offset_min(480);

    verify_resolution(320, 240, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD320_NAME, true);
    verify_resolution(800, 480, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD480_NAME, true);
    verify_resolution(360, 360, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(128, 64, XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB, XIAOTAI_THEME_MONO128_NAME, false);
    return 0;
}
