// SPDX-License-Identifier: MIT
#undef NDEBUG
/* Multi-resolution offscreen RGB888 screenshot regression test for Layer-1
 * app/ui_core + lcd320, lcd480, compact and a FRAME fixture:
 *   - 320x240 RGB565 -> lcd320  (18 px body font)
 *   - 480x320, 800x480 and 1024x600 -> lcd480; full UI 480x480 -> lcd480-square
 *   - 320x480, 360x360 and 368x448 -> compact; also 368x448 -> lcd320
 *   - 128x64  MONO1_VLSB -> test FRAME backend, expanded to RGB888
 *
 * Also verifies thread-safe xiaotai_ui_host_preview() copy-out under
 * concurrent reader + renderer + display teardown/reset cycles (ASan/UBSan/LSan).
 */
#include "lvgl.h"
#include "../compact/src/compact.h"
#include "../internal/lcd_caption_format.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/clock.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "theme_routes.h"
#include "frame_theme.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/view.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Evaluate calls even when the surrounding build disables assertions. */
#define CHECK(...) do { \
    if (!(__VA_ARGS__)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__); abort(); } \
} while (0)

typedef struct {
    uint16_t width;
    uint16_t height;
    xiaotai_ui_surface_pixel_format_t pixel_format;
    xiaotai_mutex_t lock;
    uint8_t *rgb888; /* packed width * height * 3 */
    bool check_clock;
    atomic_bool check_ap;
    char clock_text[6];
    lv_area_t clock_box, caption_box;
    atomic_bool check_settings, check_incoming_call, watch_ring;
    atomic_bool check_caption, caption_seen;
    atomic_uint geometry_seen;
    atomic_uint settings_seen, incoming_call_checked, ringing_frames;
    atomic_int incoming_card_height;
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

static const xiaotai_view_action_t settings_actions[] = {
    {.label = "重新配网", .icon = XIAOTAI_ICON_WIFI, .intent = "wifi.setup", .style = XIAOTAI_STYLE_DESTRUCTIVE},
    {.label = "重置设备", .icon = XIAOTAI_ICON_REFRESH, .intent = "reset", .style = XIAOTAI_STYLE_DESTRUCTIVE},
    {.label = "网络信息", .icon = XIAOTAI_ICON_WIFI, .intent = "network"},
    {.label = "返回", .icon = XIAOTAI_ICON_BACK, .intent = "back", .role = XIAOTAI_ROLE_BACK},
};

/* Inspect live widgets on the rendering thread, after flex has placed them. */
static unsigned check_settings_buttons(lv_obj_t *obj)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return 0;
    unsigned seen = 0;
    if (lv_obj_check_type(obj, &lv_label_class)) {
        for (unsigned i = 0; i < 4; ++i) {
            const char *text = lv_label_get_text(obj);
            if (strcmp(text, settings_actions[i].label)) continue;
            lv_obj_t *button = lv_obj_get_parent(obj);
            lv_area_t content, label, bounds, screen;
            lv_obj_get_coords(button, &bounds);
            lv_obj_get_coords(lv_obj_get_screen(obj), &screen);
            assert(bounds.x1 >= screen.x1 && bounds.x2 <= screen.x2);
            assert(bounds.y1 >= screen.y1 && bounds.y2 <= screen.y2);
            lv_obj_get_content_coords(button, &content);
            lv_obj_get_coords(obj, &label);
            lv_point_t size;
            lv_text_get_size(&size, text, lv_obj_get_style_text_font(obj, 0),
                             lv_obj_get_style_text_letter_space(obj, 0), 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            assert(size.x <= lv_obj_get_content_width(button));
            assert(size.x <= lv_obj_get_width(obj));
            assert(label.x1 >= content.x1 && label.x2 <= content.x2);
            assert(label.y1 >= content.y1 && label.y2 <= content.y2);
            lv_obj_t *icon = lv_obj_get_child(button, 0);
            if (icon != obj && !lv_obj_has_flag(icon, LV_OBJ_FLAG_HIDDEN)) {
                lv_area_t glyph;
                lv_obj_get_coords(icon, &glyph);
                assert(glyph.x1 >= content.x1 && glyph.x2 < label.x1);
            }
            seen |= 1U << i;
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        seen |= check_settings_buttons(lv_obj_get_child(obj, i));
    return seen;
}

typedef struct {
    bool found;
    lv_area_t box;
    lv_obj_t *parent;
} widget_rect_t;

static bool areas_overlap(const lv_area_t *a, const lv_area_t *b)
{
    return a->x1 <= b->x2 && a->x2 >= b->x1 && a->y1 <= b->y2 && a->y2 >= b->y1;
}

static bool area_inside(const lv_area_t *inner, const lv_area_t *outer)
{
    return inner->x1 >= outer->x1 && inner->x2 <= outer->x2 &&
           inner->y1 >= outer->y1 && inner->y2 <= outer->y2;
}

typedef struct {
    widget_rect_t title, subtitle, status, avatar, reject_btn, accept_btn;
} incoming_call_rects_t;

static void collect_incoming_call_rects(lv_obj_t *obj, incoming_call_rects_t *out)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const char *text = lv_label_get_text(obj);
        lv_area_t area;
        lv_obj_get_coords(obj, &area);
        if (!strcmp(text, "视频通话")) {
            out->title = (widget_rect_t){true, area, lv_obj_get_parent(obj)};
        } else if (!strcmp(text, "妈妈")) {
            out->subtitle = (widget_rect_t){true, area, lv_obj_get_parent(obj)};
        } else if (!strcmp(text, "接听后对方可见画面")) {
            out->status = (widget_rect_t){true, area, lv_obj_get_parent(obj)};
        } else if (!strcmp(text, "妈")) {
            lv_obj_t *badge = lv_obj_get_parent(obj);
            lv_area_t barea;
            lv_obj_get_coords(badge, &barea);
            out->avatar = (widget_rect_t){true, barea, lv_obj_get_parent(badge)};
        } else if (!strcmp(text, "拒接")) {
            lv_obj_t *btn = lv_obj_get_parent(obj);
            lv_area_t barea;
            lv_obj_get_coords(btn, &barea);
            out->reject_btn = (widget_rect_t){true, barea, lv_obj_get_parent(btn)};
        } else if (!strcmp(text, "接听")) {
            lv_obj_t *btn = lv_obj_get_parent(obj);
            lv_area_t barea;
            lv_obj_get_coords(btn, &barea);
            out->accept_btn = (widget_rect_t){true, barea, lv_obj_get_parent(btn)};
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        collect_incoming_call_rects(lv_obj_get_child(obj, i), out);
}

static bool check_incoming_call_geometry(capture_surface_t *s, lv_obj_t *root)
{
    incoming_call_rects_t r = {0};
    collect_incoming_call_rects(root, &r);
    if (!r.title.found || !r.subtitle.found || !r.status.found || !r.reject_btn.found || !r.accept_btn.found)
        return false;
    lv_obj_t *container = r.title.parent;
    assert(container != NULL);
    assert(r.subtitle.parent == container && r.status.parent == container);
    assert(r.reject_btn.parent == container && r.accept_btn.parent == container);
    lv_area_t card;
    lv_obj_get_coords(container, &card);
    const int32_t card_h = lv_area_get_height(&card);
    atomic_store(&s->incoming_card_height, (int)card_h);

    /* Every widget must remain strictly inside the card/page bounds. */
    assert(area_inside(&r.title.box, &card));
    assert(area_inside(&r.subtitle.box, &card));
    assert(area_inside(&r.status.box, &card));
    assert(area_inside(&r.reject_btn.box, &card));
    assert(area_inside(&r.accept_btn.box, &card));
    assert(r.avatar.found);
    assert(r.avatar.parent == container);
    assert(area_inside(&r.avatar.box, &card));

    /* Zero overlap between title, avatar, subtitle, status, and action buttons. */
    const lv_area_t parts[] = {r.title.box, r.subtitle.box, r.status.box, r.reject_btn.box, r.accept_btn.box};
    for (size_t i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i) {
        for (size_t j = i + 1; j < sizeof(parts) / sizeof(parts[0]); ++j) {
            assert(!areas_overlap(&parts[i], &parts[j]));
        }
        assert(!areas_overlap(&r.avatar.box, &parts[i]));
    }
    /* Reject on the left, Accept on the right. */
    assert(r.reject_btn.box.x2 < r.accept_btn.box.x1);
    return true;
}

/* Model a panel whose render + transfer takes longer than a pulse period.
 * Count actual dirty frames, not strips or idle refresh requests. */
static void slow_frame(lv_event_t *event)
{
    capture_surface_t *surf = lv_event_get_user_data(event);
    atomic_fetch_add(&surf->ringing_frames, 1);
    xiaotai_delay_ms(80);
}

static bool has_caption(lv_obj_t *obj, lv_area_t *box)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return false;
    if (lv_obj_check_type(obj, &lv_label_class) &&
        !strcmp(lv_label_get_text(obj), "好[微笑][赞][U+20000]")) {
        lv_area_t parent;
        lv_obj_get_coords(obj, box);
        lv_obj_get_coords(lv_obj_get_parent(obj), &parent);
        assert(area_inside(box, &parent));
        return true;
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        if (has_caption(lv_obj_get_child(obj, i), box)) return true;
    return false;
}

static void capture_clock(capture_surface_t *s, lv_obj_t *obj)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const char *text = lv_label_get_text(obj);
        if (strlen(text) == 5 && text[2] == ':') {
            memcpy(s->clock_text, text, sizeof(s->clock_text));
            lv_obj_get_coords(obj, &s->clock_box);
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        capture_clock(s, lv_obj_get_child(obj, i));
}

/* The title identifies the fixture. Inspect actual bounds before clipping:
 * the public control list omits fully clipped widgets. */
static void check_compact_geometry(capture_surface_t *s, lv_obj_t *obj)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
    if (!lv_obj_check_type(obj, &lv_label_class)) {
        for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
            check_compact_geometry(s, lv_obj_get_child(obj, i));
        return;
    }
    const char *title = lv_label_get_text(obj);
    static const char *const fixtures[] = {"Clock", "Time", "Home", "PIN", "Sheet"};
    const unsigned next = atomic_load(&s->geometry_seen);
    if (next >= sizeof(fixtures) / sizeof(fixtures[0]) || strcmp(title, fixtures[next])) return;
    lv_obj_t *box = lv_obj_get_parent(lv_obj_get_parent(obj));
    lv_area_t screen, bounds;
    lv_obj_get_coords(lv_screen_active(), &screen);
    lv_obj_get_content_coords(box, &bounds);
    assert(area_inside(&bounds, &screen));
    const bool home = !strcmp(title, "Home");
    if (home) {
        /* Read the rendered clock, date, orb and caption before clipping. */
        lv_obj_t *clock = lv_obj_get_child(box, 1);
        lv_obj_t *orb = lv_obj_get_child(box, 3);
        assert(strchr(lv_label_get_text(clock), ':'));
        assert(lv_obj_get_width(orb) == lv_obj_get_height(orb) && lv_obj_get_height(orb) > 0);
        lv_obj_t *note = lv_obj_get_child(box, 4);
        lv_obj_t *text = lv_obj_get_child(note, 0);
        lv_area_t caption, frame;
        assert(!strcmp(lv_label_get_text(text), "Ready"));
        lv_obj_get_coords(text, &caption);
        lv_obj_get_content_coords(note, &frame);
        assert(area_inside(&caption, &frame));
    }
    int32_t bottom = bounds.y1 - 1;
    for (uint32_t i = 0; i < lv_obj_get_child_count(box); ++i) {
        lv_obj_t *child = lv_obj_get_child(box, i);
        lv_area_t area;
        lv_obj_get_coords(child, &area);
        assert(area_inside(&area, &bounds));
        /* Leave at least one blank row between the home content bands. */
        const int gap = home && i >= 2 && i <= 4 ? 1 : 0;
        assert(area.y1 > bottom + gap);
        bottom = area.y2;
    }
    if (!strcmp(title, "PIN") || !strcmp(title, "Sheet")) {
        lv_obj_t *body = lv_obj_get_child(box, 1), *pad = lv_obj_get_child(box, 2);
        assert(lv_obj_get_scroll_bottom(body) <= 0);
        assert(lv_obj_get_child_count(pad) == 12);
        assert(lv_obj_get_height(lv_obj_get_child(pad, 0)) >= 20);
        assert(lv_obj_get_y(lv_obj_get_child(pad, 0)) == lv_obj_get_y(lv_obj_get_child(pad, 2)));
        assert(lv_obj_get_y(lv_obj_get_child(pad, 2)) < lv_obj_get_y(lv_obj_get_child(pad, 3)));
        assert(lv_obj_is_visible(lv_obj_get_child(box, 3)));
        if (!strcmp(title, "Sheet")) {
            lv_obj_t *footer = lv_obj_get_child(box, 3);
            assert(lv_obj_get_y(lv_obj_get_child(footer, 0)) < lv_obj_get_y(lv_obj_get_child(footer, 3)));
        }
    }
    atomic_fetch_add(&s->geometry_seen, 1);
}

static const xiaotai_view_item_t ap_steps[] = {
    {.label = "1. 手机连接设备热点（无需密码）\n提示“无互联网”是正常的", .detail = "XiaoTai-A1B2"},
    {.label = "2. 选择要连接的 Wi-Fi 并输入密码\n配网页没自动弹出？用浏览器访问", .detail = "http://192.168.6.1"},
};

static const xiaotai_view_t ap_view = {
    .kind = XIAOTAI_VIEW_CODE, .id = "setup.ap", .title = "配置网络", .subtitle = "连接 2.4 GHz Wi-Fi，让设备上线",
    .items = ap_steps, .item_count = 2,
};

/* Inspect the laid-out labels on the display thread. Measuring each complete
 * string detects clipping even when its widget itself fits the screen. */
static void check_ap_labels(lv_obj_t *obj, lv_area_t boxes[6], unsigned *seen)
{
    if (lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN)) return;
#if LV_USE_QRCODE
    CHECK(!lv_obj_check_type(obj, &lv_qrcode_class));
#endif
    CHECK(!lv_obj_check_type(obj, &lv_image_class));
    if (lv_obj_check_type(obj, &lv_label_class)) {
        const char *text = lv_label_get_text(obj);
        if (!*text) return;
        const char *expected[] = {ap_view.title, ap_view.subtitle, ap_steps[0].label,
                                  ap_steps[0].detail, ap_steps[1].label, ap_steps[1].detail};
        unsigned i = 0;
        while (i < 6 && strcmp(text, expected[i])) ++i;
        CHECK(i < 6 && !(*seen & (1U << i)));
        *seen |= 1U << i;
        lv_obj_get_content_coords(obj, &boxes[i]);
        lv_point_t size;
        const lv_font_t *font = lv_obj_get_style_text_font(obj, 0);
        CHECK(lv_font_get_line_height(font) >= 18);
        lv_text_get_size(&size, text, font, lv_obj_get_style_text_letter_space(obj, 0),
                         lv_obj_get_style_text_line_space(obj, 0), LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        CHECK(size.x <= lv_area_get_width(&boxes[i]) && size.y <= lv_area_get_height(&boxes[i]));
        for (lv_obj_t *p = lv_obj_get_parent(obj); p; p = lv_obj_get_parent(p)) {
            lv_area_t bounds;
            lv_obj_get_coords(p, &bounds);
            CHECK(area_inside(&boxes[i], &bounds));
        }
    }
    for (uint32_t i = 0; i < lv_obj_get_child_count(obj); ++i)
        check_ap_labels(lv_obj_get_child(obj, i), boxes, seen);
}

static bool check_ap_geometry(unsigned height)
{
    lv_area_t boxes[6];
    unsigned seen = 0;
    check_ap_labels(lv_screen_active(), boxes, &seen);
    if (!seen) return false; /* The initial empty screen can still be flushing. */
    CHECK(seen == 0x3f);
    for (unsigned i = 1; i < 6; ++i) CHECK(boxes[i].y1 > boxes[i - 1].y2);
    CHECK(boxes[1].y1 - boxes[0].y2 < (int32_t)height / 6);
    return true;
}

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

    if (atomic_load(&s->check_ap) && check_ap_geometry(s->height))
        atomic_store(&s->check_ap, false);
    if (s->width == 300 && s->height == 300) check_compact_geometry(s, lv_screen_active());
    if (atomic_exchange(&s->watch_ring, false))
        lv_display_add_event_cb(lv_display_get_default(), slow_frame, LV_EVENT_RENDER_START, s);
    if (atomic_load(&s->check_settings))
        atomic_store(&s->settings_seen, check_settings_buttons(lv_screen_active()));
    if (atomic_load(&s->check_incoming_call) && check_incoming_call_geometry(s, lv_screen_active()))
        atomic_fetch_add(&s->incoming_call_checked, 1U);

    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    if (s->check_clock) capture_clock(s, lv_screen_active());
    if (atomic_load(&s->check_caption) && has_caption(lv_screen_active(), &s->caption_box))
        atomic_store(&s->caption_seen, true);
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

/* Deterministic render fence: stages `view` on the owner thread, then
 * linearizes through xiaotai_ui_controls() / xiaotai_ui_capture() (which
 * ui_diag_step() defers until all staged views have been taken, rendered,
 * and flushed through surface.ops.present() and s_preview). */
static void show_and_settle(capture_surface_t *surf, const xiaotai_view_t *view, bool lvgl_theme)
{
    CHECK(xiaotai_run(show_owner_cb, (void *)view) == XIAOTAI_OK);
    CHECK(xiaotai_signal_take(&s_sync, 5000U));

    if (lvgl_theme) {
        xiaotai_ui_control_t ctls[16];
        size_t count = 0;
        const xiaotai_err_t err = xiaotai_ui_controls(0, ctls, 16, &count, 5000U);
        assert(err == XIAOTAI_OK);
        const bool narrow_call = view->kind == XIAOTAI_VIEW_CALL && view->action_count >= 4 &&
                                 surf->width <= 320 && surf->width <= surf->height;
        if (narrow_call) assert(count == view->action_count);
        for (size_t i = 0; i < count && i < 16U; ++i) {
            /* Only the landscape LCD uses five-character buttons; compact uses round icons. */
            if (surf->width == 320 && surf->height == 240 &&
                (!strcmp(ctls[i].intent, "call.mute") || !strcmp(ctls[i].intent, "call.camera")))
                assert(ctls[i].width >= 5 * 18);
            assert(ctls[i].width > 0 && ctls[i].height > 0);
            assert(ctls[i].x >= 0 && ctls[i].y >= 0);
            assert((uint32_t)ctls[i].x + ctls[i].width <= surf->width);
            assert((uint32_t)ctls[i].y + ctls[i].height <= surf->height);
            if (view->kind == XIAOTAI_VIEW_CALL && ctls[i].layer == view->layer) {
                for (size_t j = 0; j < i; ++j) {
                    if (ctls[j].layer != view->layer) continue;
                    if (narrow_call)
                        assert(ctls[i].x + ctls[i].width < ctls[j].x || ctls[j].x + ctls[j].width < ctls[i].x);
                    assert(ctls[i].x + ctls[i].width <= ctls[j].x || ctls[j].x + ctls[j].width <= ctls[i].x ||
                           ctls[i].y + ctls[i].height <= ctls[j].y || ctls[j].y + ctls[j].height <= ctls[i].y);
                }
            }
        }
    } else {
        xiaotai_ui_capture_t cap = {0};
        CHECK(xiaotai_ui_capture(0, &cap, 5000U) == XIAOTAI_OK);
        xiaotai_ui_capture_free(&cap);
    }

    if (view->layer == XIAOTAI_LAYER_PAGE && view->id) {
        xiaotai_ui_info_t info;
        CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
        assert(!strcmp(info.page, view->id));
    }
    assert(atomic_load(&surf->presents) > 0U);
    assert(atomic_load(&surf->out_of_bounds) == 0U);
}

/* Wait for the periodic sample without posting another view or waking the UI.
 * Fence the last strip before hashing only the label, not the animated face. */
static uint32_t wait_home_clock(capture_surface_t *s, const char *expected)
{
    const int64_t deadline = xiaotai_time_us() + 3000000;
    for (;;) {
        (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
        const bool matched = !strcmp(s->clock_text, expected);
        if (!matched && xiaotai_time_us() >= deadline) {
            fprintf(stderr, "home clock: expected %s, got %s\n", expected, s->clock_text);
            assert(matched);
        }
        xiaotai_mutex_unlock(&s->lock);
        if (matched) break;
        xiaotai_delay_ms(10);
    }
    xiaotai_ui_control_t controls[16];
    size_t count = 0;
    CHECK(xiaotai_ui_controls(0, controls, 16, &count, 5000U) == XIAOTAI_OK);
    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    const lv_area_t box = s->clock_box;
    assert(box.x1 >= 0 && box.x2 < s->width && box.y1 >= 0);
    /* Compact places the clock above the face, not inside the top bar. */
    if (s->width > s->height) assert(box.y2 < s->height / 5);
    else assert(box.y2 < s->height / 2);
    uint32_t hash = UINT32_C(2166136261);
    unsigned ink_rows = 0;
    for (int y = box.y1; y <= box.y2; ++y) {
        const uint8_t *row = s->rgb888 + ((size_t)y * s->width + box.x1) * 3U;
        bool lit = false;
        for (int i = 0; i < lv_area_get_width(&box) * 3; ++i) {
            /* Small LCD clocks use muted #98a3ad rather than white. */
            lit |= row[i] >= (s->width == 1024 ? 200 : 140);
            hash = (hash ^ row[i]) * UINT32_C(16777619);
        }
        if (lit) ++ink_rows;
    }
    if (expected[0] != '-') assert(ink_rows >= (s->width == 1024 ? 32U : 8U));
    xiaotai_mutex_unlock(&s->lock);
    return hash;
}

static void verify_home_clock(capture_surface_t *s)
{
    xiaotai_ui_info_t info;
    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    const uint32_t shown = info.shown;
    if (s->width == 320 && s->height == 240) {
        CHECK(!xiaotai_clock_synced());
        wait_home_clock(s, "--:--");
    }
    const int64_t epoch = 1767270845000LL; /* 12:34 UTC, display at UTC+8 */
    CHECK(xiaotai_clock_set_unix_ms(epoch) == XIAOTAI_OK);
    const uint32_t first = wait_home_clock(s, "20:34");
    CHECK(xiaotai_clock_set_unix_ms(epoch + 60000) == XIAOTAI_OK);
    const uint32_t second = wait_home_clock(s, "20:35");
    assert(second != first);
    fprintf(stderr, "%ux%u clock 20:34=%08x 20:35=%08x\n", s->width, s->height, first, second);
    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK && info.shown == shown);

    xiaotai_view_t overlay = {.kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_OVERLAY,
                              .id = "cover", .title = "Notice"};
    show_and_settle(s, &overlay, true);
    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK && !strcmp(info.overlay, overlay.id));
    CHECK(xiaotai_clock_set_unix_ms(epoch + 120000) == XIAOTAI_OK);
    overlay.flags = XIAOTAI_VIEW_DISMISS;
    show_and_settle(s, &overlay, true);
    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK && !info.overlay[0] && !strcmp(info.page, "home"));
    wait_home_clock(s, "20:36");
    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    s->check_clock = false;
    xiaotai_mutex_unlock(&s->lock);
}

static xiaotai_err_t register_all_themes(void)
{
    CHECK(xiaotai_engine_theme_lcd320_init() == XIAOTAI_OK);
    CHECK(xiaotai_engine_theme_lcd480_init() == XIAOTAI_OK);
    const xiaotai_ui_surface_t portrait = {.width = 368, .height = 448,
                                           .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    CHECK(xiaotai_ui_theme_select(&portrait) == &xiaotai_theme_lcd320);
    CHECK(xiaotai_engine_theme_compact_init() == XIAOTAI_OK);
    CHECK(frame_theme_init() == XIAOTAI_OK);
    return XIAOTAI_OK;
}

static void check_ink(capture_surface_t *s, const lv_area_t *box)
{
    const lv_area_t screen = {0, 0, s->width - 1, s->height - 1};
    (void)xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    assert(area_inside(box, &screen));
    unsigned bright = 0, dark = 0;
    for (int y = box->y1; y <= box->y2; ++y) {
        for (int x = box->x1; x <= box->x2; ++x) {
            const uint8_t *p = s->rgb888 + 3U * ((size_t)y * s->width + x);
            bright += p[0] >= 180 || p[1] >= 180 || p[2] >= 180;
            dark += p[0] < 100 && p[1] < 100 && p[2] < 100;
        }
    }
    xiaotai_mutex_unlock(&s->lock);
    assert(bright >= 32 && dark >= 32);
}

static void check_home_geometry(capture_surface_t *s, bool compact)
{
    const uint16_t width = s->width, height = s->height;
    xiaotai_ui_control_t controls[16];
    size_t count = 0;
    CHECK(xiaotai_ui_controls(0, controls, 16, &count, 5000U) == XIAOTAI_OK);
    lv_area_t face = {0}, phone = {0};
    for (size_t i = 0; i < count && i < 16; ++i) {
        const xiaotai_ui_control_t *c = &controls[i];
        const lv_area_t box = {c->x, c->y, c->x + c->width - 1, c->y + c->height - 1};
        if (!strcmp(c->intent, "ai.start")) face = box;
        if (!strcmp(c->intent, "call.quick")) phone = box;
    }
    fprintf(stderr, "%ux%u home: face=(%d,%d)-(%d,%d) phone=(%d,%d)-(%d,%d)\n",
            width, height, face.x1, face.y1, face.x2, face.y2, phone.x1, phone.y1, phone.x2, phone.y2);
    const lv_area_t screen = {0, 0, width - 1, height - 1};
    assert(face.x2 > face.x1 && phone.x2 > phone.x1);
    assert(area_inside(&face, &screen) && area_inside(&phone, &screen));
    assert(area_inside(&s->clock_box, &screen));
    assert(!areas_overlap(&s->clock_box, &face));
    assert(!areas_overlap(&s->clock_box, &phone));
    assert(!areas_overlap(&face, &phone));
    check_ink(s, &face);
    if (compact) return;
    assert(phone.x1 > width / 2 && phone.y1 > height / 2);
    assert(face.x1 > 0 && face.x2 < width - 1);
    assert(face.x1 + face.x2 == width - 1 && face.y1 + face.y2 == height - 1);
    if (width == 320) assert(lv_area_get_width(&face) == 224 && lv_area_get_height(&face) == 108);
    if (width == 480) assert(lv_area_get_width(&face) == 298 && lv_area_get_height(&face) == 144);
    if (width == 1024) assert(lv_area_get_width(&face) == 560 && lv_area_get_height(&face) == 270);
}

static void verify_resolution(uint16_t width, uint16_t height,
                              xiaotai_ui_surface_pixel_format_t pixel_format,
                              const char *expected_theme, bool lvgl_theme)
{
    const size_t rgb_bytes = (size_t)width * height * 3U;
    capture_surface_t surf = {
        .width = width,
        .height = height,
        .pixel_format = pixel_format,
        .check_clock = lvgl_theme,
    };
    CHECK(xiaotai_mutex_init(&surf.lock) == XIAOTAI_OK);
    surf.rgb888 = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)width * height, 3U);
    assert(surf.rgb888 != NULL);
    uint8_t *preview_buf = lvgl_theme ? xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)width * height, 3U) : NULL;
    assert(!lvgl_theme || preview_buf != NULL);
    CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);

    const xiaotai_ui_surface_t desc = {
        .version = XIAOTAI_UI_SURFACE_VERSION,
        .size = sizeof(desc),
        .width = width,
        .height = height,
        .pixel_format = pixel_format,
        .flags = width == 480 && height == 480 ? XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE : 0,
        .mode = lvgl_theme ? XIAOTAI_UI_SURFACE_PARTIAL : XIAOTAI_UI_SURFACE_FULL,
        .strip_rows = lvgl_theme ? 32U : 0U,
        .ops = {.present = surf_present},
        .ctx = &surf,
    };
    xiaotai_ui_reset();
    CHECK(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

    static const xiaotai_module_t ui_mod = {
        .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start
    };
    /* Compact normally wins on portrait panels. Also exercise the LCD fallback without it. */
    const bool lcd_fallback = width < height && !strcmp(expected_theme, XIAOTAI_THEME_LCD320_NAME);
    const xiaotai_application_t app = {.name = "themes_app",
        .init = lcd_fallback ? xiaotai_engine_theme_lcd320_init : register_all_themes};
    static const xiaotai_module_t *const mods[] = {&ui_mod};
    const xiaotai_application_t *const apps[] = {&app};
    CHECK(xiaotai_framework_start(&(xiaotai_framework_config_t){
        .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
    }) == XIAOTAI_OK);

    xiaotai_ui_info_t info;
    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.ready && info.width == width && info.height == height);
    assert(!strcmp(info.theme, expected_theme));
    if (!lcd_fallback) check_theme_routes();
    if (lvgl_theme && !lcd_fallback) {
        atomic_store(&surf.check_ap, true);
        show_and_settle(&surf, &ap_view, true);
        CHECK(!atomic_load(&surf.check_ap));
    }

    static const xiaotai_view_indicator_t inds[] = {
        {.icon = XIAOTAI_ICON_WIFI, .level = 3},
        {.icon = XIAOTAI_ICON_VOLUME, .level = 75},
    };
    static const xiaotai_view_action_t home_actions[] = {
        {.role = XIAOTAI_ROLE_PRIMARY, .intent = "ai.start"},
        {.role = XIAOTAI_ROLE_AUX, .icon = XIAOTAI_ICON_PHONE, .intent = "call.quick"},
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
        {.role = XIAOTAI_ROLE_AUX, .icon = XIAOTAI_ICON_MIC, .label = "麦克风已开", .intent = "call.mute"},
        {.icon = XIAOTAI_ICON_CAMERA, .label = "摄像头已开", .intent = "call.camera"},
        {.icon = XIAOTAI_ICON_REFRESH, .label = "旋转画面", .intent = "call.rotate"},
        {.role = XIAOTAI_ROLE_BACK, .style = XIAOTAI_STYLE_DESTRUCTIVE, .icon = XIAOTAI_ICON_HANGUP, .label = "挂断", .intent = "call.hangup"},
        {.icon = XIAOTAI_ICON_VOLUME, .label = "扬声器已开", .intent = "call.volume"},
    };

    /* The 300x300 fixture also runs the full page and geometry suite. */
    if (width < 320 && !strcmp(expected_theme, XIAOTAI_THEME_COMPACT_NAME)) {
        xiaotai_view_t call = {.kind = XIAOTAI_VIEW_CALL, .id = "call", .actions = call_actions};
        for (size_t n = 4; n <= 5; ++n) {
            call.action_count = n;
            show_and_settle(&surf, &call, true);
        }
        if (width != 300 || height != 300) {
            CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
            goto teardown;
        }
    }

    const xiaotai_view_t views[] = {
        {.kind = XIAOTAI_VIEW_HOME, .id = "home", .title = "小钛", .status = "已在线",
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
         .actions = call_actions, .action_count = 4},
        {.kind = XIAOTAI_VIEW_NOTICE, .id = "notice", .title = "网络状态",
         .text = "无线网络已连接，当前信号良好。", .status = "192.168.1.10"},
    };

    const size_t total = (size_t)width * height;
    /* Sparse text-only notice views on 800x480 (384,000 px) draw ~2,500-4,000
     * ink pixels (~0.7-1.0% of canvas); verify non-trivial ink on every panel. */
    const size_t min_lit = total >= 200000U ? 1500U : total / 100U;
    uint32_t prev_hash = 0;
    unsigned hash_changes = 0;
    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); ++i) {
        show_and_settle(&surf, &views[i], lvgl_theme);

        (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
        const rgb888_metrics_t m = analyze_rgb888(surf.rgb888, width, height);
        xiaotai_mutex_unlock(&surf.lock);

        assert(m.lit_pixels >= min_lit && m.lit_pixels < total);
        assert(m.distinct_buckets >= 2U);
        assert(m.top_lit > 0U && m.mid_lit > 0U);
        if (lvgl_theme) {
            /* LVGL themes must publish a thread-safe RGB888 copy matching surface present. */
            uint16_t pw = 0, ph = 0;
            CHECK(xiaotai_ui_host_preview(0, &pw, &ph, NULL, 0U));
            assert(pw == width && ph == height);
            CHECK(!xiaotai_ui_host_preview(0, &pw, &ph, preview_buf, rgb_bytes - 1U));
            CHECK(xiaotai_ui_host_preview(0, &pw, &ph, preview_buf, rgb_bytes));
            assert(pw == width && ph == height);
            const rgb888_metrics_t pm = analyze_rgb888(preview_buf, pw, ph);
            assert(pm.lit_pixels >= min_lit && pm.distinct_buckets >= 2U);
            assert(pm.top_lit > 0U && pm.mid_lit > 0U);
            const size_t diff = pm.lit_pixels > m.lit_pixels ? pm.lit_pixels - m.lit_pixels : m.lit_pixels - pm.lit_pixels;
            assert(diff <= total / 20U);
            if (i == 0) {
                verify_home_clock(&surf);
                check_home_geometry(&surf, !strcmp(expected_theme, XIAOTAI_THEME_COMPACT_NAME));
            }
        }

        if (i > 0 && m.fnv1a != prev_hash) ++hash_changes;
        prev_hash = m.fnv1a;
        printf("  [%ux%u %s] %-6s lit=%zu/%zu buckets=%zu top=%zu mid=%zu bot=%zu hash=%08x\n",
               (unsigned)width, (unsigned)height, expected_theme, views[i].id,
               m.lit_pixels, total, m.distinct_buckets, m.top_lit, m.mid_lit, m.bot_lit, (unsigned)m.fnv1a);
        fflush(stdout);
    }

    /* Every consecutive view transition must render a distinct frame (zero stale reads). */
    assert(hash_changes == (sizeof(views) / sizeof(views[0])) - 1U);

    if (lvgl_theme) {
        xiaotai_view_t caption = views[1];
        caption.speaker = XIAOTAI_SPEAKER_ASSISTANT;
        caption.text = "好\U0001F60A\u200D\U0001F44D\uFE0F\U00020000";
        atomic_store(&surf.check_caption, true);
        show_and_settle(&surf, &caption, true);
        atomic_store(&surf.check_caption, false);
        assert(atomic_load(&surf.caption_seen));
        check_ink(&surf, &surf.caption_box);
    }

    if (width == 300) {
        xiaotai_view_t clock = {.kind = XIAOTAI_VIEW_CLOCK, .id = "clock", .title = "Clock", .text = "Next"};
        show_and_settle(&surf, &clock, true);
        clock.title = "Time";
        clock.actions = home_actions + 2;
        clock.action_count = 1;
        show_and_settle(&surf, &clock, true);
        xiaotai_view_t home = views[0];
        home.title = "Home";
        home.text = "Ready";
        show_and_settle(&surf, &home, true);
        assert(atomic_load(&surf.geometry_seen) == 3);
    }
    if (width == 368 && height == 448 && !lcd_fallback) {
        atomic_store(&surf.check_settings, true);
        for (unsigned first = 0; first < 3; ++first) {
            const xiaotai_view_t settings = {
                .kind = XIAOTAI_VIEW_FORM, .id = "settings", .title = "系统设置",
                .actions = settings_actions + first, .action_count = 4 - first,
                .fields = fields, .field_count = 2,
            };
            show_and_settle(&surf, &settings, true);
            assert(atomic_load(&surf.settings_seen) == (0xfU & (0xfU << first)));
        }
        atomic_store(&surf.check_settings, false);
    }

    /* Restore the last page for the toast comparison. */
    if (lvgl_theme) show_and_settle(&surf, &views[sizeof(views) / sizeof(views[0]) - 1], true);

    /* Overlay toast renders visibly over the active page. */
    const xiaotai_view_t toast = {
        .kind = XIAOTAI_VIEW_NOTICE, .layer = XIAOTAI_LAYER_TOAST,
        .text = "设置已保存", .duration_ms = 2000U,
    };
    show_and_settle(&surf, &toast, lvgl_theme);
    (void)xiaotai_mutex_lock(&surf.lock, XIAOTAI_WAIT_FOREVER);
    const rgb888_metrics_t tm = analyze_rgb888(surf.rgb888, width, height);
    xiaotai_mutex_unlock(&surf.lock);
    assert(tm.fnv1a != prev_hash && tm.lit_pixels >= min_lit);
    if (!lvgl_theme) assert(tm.bot_lit > 0U);

    CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
    assert(info.frames >= 8U && info.present_errors == 0U);
    assert(atomic_load(&surf.out_of_bounds) == 0U);

    if (lvgl_theme) {
        /* Active 4-button call keeps hangup on the right of mic. */
        show_and_settle(&surf, &views[5], true);
        xiaotai_ui_control_t active_ctls[16];
        size_t active_count = 0;
        CHECK(xiaotai_ui_controls(0, active_ctls, 16, &active_count, 5000U) == XIAOTAI_OK);
        int32_t mic_x = -1, hangup_x = -1;
        for (size_t i = 0; i < active_count && i < 16; ++i) {
            if (!strcmp(active_ctls[i].intent, "call.mute")) mic_x = active_ctls[i].x;
            if (!strcmp(active_ctls[i].intent, "call.hangup")) hangup_x = active_ctls[i].x;
        }
        assert(mic_x >= 0 && hangup_x > mic_x);

        /* Incoming call full-screen and overlay: reject left, accept right, zero overlap. */
        const xiaotai_view_action_t incoming[] = {
            {.label = "接听", .icon = XIAOTAI_ICON_ACCEPT, .role = XIAOTAI_ROLE_PRIMARY,
             .style = XIAOTAI_STYLE_POSITIVE, .intent = "call.answer"},
            {.label = "拒接", .icon = XIAOTAI_ICON_HANGUP, .role = XIAOTAI_ROLE_BACK,
             .style = XIAOTAI_STYLE_DESTRUCTIVE, .intent = "call.reject"},
        };
        const xiaotai_view_action_t talking_two[] = {
            {.label = "麦克风已开", .icon = XIAOTAI_ICON_MIC, .role = XIAOTAI_ROLE_AUX,
             .intent = "call.mute"},
            {.label = "挂断", .icon = XIAOTAI_ICON_HANGUP, .role = XIAOTAI_ROLE_BACK,
             .style = XIAOTAI_STYLE_DESTRUCTIVE, .intent = "call.hangup"},
        };
        const xiaotai_view_action_t dialing_one[] = {
            {.label = "挂断", .icon = XIAOTAI_ICON_HANGUP, .role = XIAOTAI_ROLE_BACK,
             .style = XIAOTAI_STYLE_DESTRUCTIVE, .intent = "call.hangup"},
        };
        const xiaotai_view_t ring_full = {
            .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_PAGE, .id = "call.active",
            .title = "视频通话", .subtitle = "妈妈", .text = "接听后对方可见画面", .status = "视频来电",
            .actions = incoming, .action_count = 2,
        };
        const xiaotai_view_t talk_two = {
            .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_PAGE, .id = "call.active",
            .title = "语音通话", .subtitle = "妈妈", .text = "语音通话", .status = "通话中",
            .timer_mode = XIAOTAI_TIMER_ELAPSED, .timer_s = 12,
            .actions = talking_two, .action_count = 2,
        };
        const xiaotai_view_t dial_view = {
            .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_PAGE, .id = "call.active",
            .title = "语音通话", .subtitle = "妈妈", .text = "语音通话", .status = "正在呼叫…",
            .actions = dialing_one, .action_count = 1,
        };
        const bool is_lcd_kit = strcmp(expected_theme, XIAOTAI_THEME_COMPACT_NAME) != 0;
        if (is_lcd_kit) {
            atomic_store(&surf.incoming_call_checked, 0U);
            atomic_store(&surf.incoming_card_height, 0);
            atomic_store(&surf.check_incoming_call, true);
        }
        show_and_settle(&surf, &ring_full, true);
        if (is_lcd_kit) {
            atomic_store(&surf.check_incoming_call, false);
            assert(atomic_load(&surf.incoming_call_checked) > 0U);
        }
        xiaotai_ui_control_t full_ctls[16];
        size_t full_count = 0;
        CHECK(xiaotai_ui_controls(0, full_ctls, 16, &full_count, 5000U) == XIAOTAI_OK);
        int32_t full_reject_x = -1, full_accept_x = -1;
        for (size_t i = 0; i < full_count && i < 16; ++i) {
            if (!strcmp(full_ctls[i].intent, "call.reject")) full_reject_x = full_ctls[i].x;
            if (!strcmp(full_ctls[i].intent, "call.answer")) full_accept_x = full_ctls[i].x;
        }
        assert(full_reject_x >= 0 && full_accept_x >= 0 && full_reject_x < full_accept_x);

        /* Same-id full-screen 2-button RINGING -> 2-button TALKING -> 2-button RINGING:
         * themes that reuse layers by shape must rebuild when button ordering flips. */
        show_and_settle(&surf, &talk_two, true);
        full_count = 0;
        CHECK(xiaotai_ui_controls(0, full_ctls, 16, &full_count, 5000U) == XIAOTAI_OK);
        int32_t talk_mic_x = -1, talk_hangup_x = -1;
        for (size_t i = 0; i < full_count && i < 16; ++i) {
            if (!strcmp(full_ctls[i].intent, "call.mute")) talk_mic_x = full_ctls[i].x;
            if (!strcmp(full_ctls[i].intent, "call.hangup")) talk_hangup_x = full_ctls[i].x;
        }
        assert(talk_mic_x >= 0 && talk_hangup_x > talk_mic_x);

        show_and_settle(&surf, &ring_full, true);
        full_count = 0;
        CHECK(xiaotai_ui_controls(0, full_ctls, 16, &full_count, 5000U) == XIAOTAI_OK);
        full_reject_x = -1;
        full_accept_x = -1;
        for (size_t i = 0; i < full_count && i < 16; ++i) {
            if (!strcmp(full_ctls[i].intent, "call.reject")) full_reject_x = full_ctls[i].x;
            if (!strcmp(full_ctls[i].intent, "call.answer")) full_accept_x = full_ctls[i].x;
        }
        assert(full_reject_x >= 0 && full_accept_x >= 0 && full_reject_x < full_accept_x);

        /* Single-button DIALING keeps hangup horizontally centered. */
        show_and_settle(&surf, &dial_view, true);
        full_count = 0;
        CHECK(xiaotai_ui_controls(0, full_ctls, 16, &full_count, 5000U) == XIAOTAI_OK);
        int32_t dial_mid = -1;
        for (size_t i = 0; i < full_count && i < 16; ++i) {
            if (!strcmp(full_ctls[i].intent, "call.hangup"))
                dial_mid = full_ctls[i].x + (int32_t)full_ctls[i].width / 2;
        }
        assert(dial_mid >= (int32_t)width / 2 - 4 && dial_mid <= (int32_t)width / 2 + 4);

        const xiaotai_view_t ring = {
            .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_OVERLAY, .id = "call.incoming",
            .title = "视频通话", .subtitle = "妈妈", .text = "接听后对方可见画面", .status = "视频来电",
            .emotion = "ringing", .actions = incoming, .action_count = 2,
        };
        xiaotai_view_t talk = views[1];
        talk.id = "ai.talk";
        if (width == 320 && height == 240) atomic_store(&surf.watch_ring, true);
        show_and_settle(&surf, &talk, true);
        if (is_lcd_kit) {
            atomic_store(&surf.incoming_call_checked, 0U);
            atomic_store(&surf.incoming_card_height, 0);
            atomic_store(&surf.check_incoming_call, true);
        }
        show_and_settle(&surf, &ring, true);
        if (is_lcd_kit) {
            atomic_store(&surf.check_incoming_call, false);
            assert(atomic_load(&surf.incoming_call_checked) > 0U);
            const int min_card_h = height == 240 ? 220 : height == 320 ? 290 :
                                   height == 448 ? 410 : height == 600 ? 384 : 440;
            fprintf(stderr, "%ux%u incoming height=%d\n", width, height, atomic_load(&surf.incoming_card_height));
            assert(atomic_load(&surf.incoming_card_height) >= min_card_h);
        }
        CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
        assert(!strcmp(info.page, talk.id) && !strcmp(info.overlay, ring.id));
        if (width == 320 && height == 240) {
            const uint32_t shown = info.shown;
            const unsigned start = atomic_load(&surf.ringing_frames);
            assert(start > 0);
            xiaotai_delay_ms(560);
            const unsigned frames = atomic_load(&surf.ringing_frames) - start;
            printf("ringing: dirty frames in 560 ms = %u\n", frames);
            CHECK(xiaotai_ui_inspect(0, &info) == XIAOTAI_OK);
            assert(info.shown == shown && !strcmp(info.overlay, ring.id));
            assert(frames <= 2); /* settle and at most one elapsed-time update */
        }
        xiaotai_ui_control_t controls[16];
        size_t count = 0;
        CHECK(xiaotai_ui_controls(0, controls, 16, &count, 5000U) == XIAOTAI_OK);
        int32_t ov_reject_x = -1, ov_accept_x = -1;
        for (size_t i = 0; i < count && i < 16; ++i) {
            if (!strcmp(controls[i].intent, "call.answer")) ov_accept_x = controls[i].x;
            if (!strcmp(controls[i].intent, "call.reject")) ov_reject_x = controls[i].x;
        }
        assert(ov_reject_x >= 0 && ov_accept_x >= 0 && ov_reject_x < ov_accept_x);

        if (width == 320 && height == 240) {
            /* Standalone waiting call / H5 live-view page on a slow panel must
             * also suppress the 60 ms pulse ring instead of continuously marking
             * the screen dirty. */
            const xiaotai_view_t live_view = {
                .kind = XIAOTAI_VIEW_CALL, .layer = XIAOTAI_LAYER_PAGE, .id = "call.live_view",
                .title = "实时查看", .subtitle = "正在建立实时画面…", .status = "实时监控中",
                .actions = dialing_one, .action_count = 1,
            };
            show_and_settle(&surf, &live_view, true);
            const unsigned live_start = atomic_load(&surf.ringing_frames);
            xiaotai_delay_ms(560);
            const unsigned live_frames = atomic_load(&surf.ringing_frames) - live_start;
            printf("live_view slow panel: dirty frames in 560 ms = %u\n", live_frames);
            assert(live_frames <= 2);
        }
    }
    if (width == 300) {
        const xiaotai_view_field_t pin = {.kind = XIAOTAI_FIELD_DIGITS, .label = "Code", .max = 4, .intent = "pin"};
        const xiaotai_view_action_t actions[] = {
            {.label = "OK", .role = XIAOTAI_ROLE_PRIMARY, .intent = "submit"},
            {.label = "Back", .role = XIAOTAI_ROLE_BACK, .intent = "back"},
            {.label = "A", .intent = "a"}, {.label = "B", .intent = "b"}, {.label = "C", .intent = "c"},
        };
        xiaotai_view_t form = {.kind = XIAOTAI_VIEW_FORM, .id = "pin", .title = "PIN",
            .fields = &pin, .field_count = 1, .actions = actions, .action_count = 2, .status = "Enter code"};
        show_and_settle(&surf, &form, true);
        form.layer = XIAOTAI_LAYER_OVERLAY;
        form.title = "Sheet";
        form.status = NULL;
        form.action_count = 5;
        show_and_settle(&surf, &form, true);
        assert(atomic_load(&surf.geometry_seen) == 5);
    }
teardown:
    xiaotai_ui_reset();
    xiaotai_framework_reset();
    /* After teardown, preview must cleanly report unavailable without UAF. */
    if (lvgl_theme) {
        uint16_t pw = 0, ph = 0;
        CHECK(!xiaotai_ui_host_preview(0, &pw, &ph, preview_buf, rgb_bytes));
    }
    xiaotai_signal_deinit(&s_sync);
    xiaotai_mem_free(preview_buf);
    xiaotai_mem_free(surf.rgb888);
    xiaotai_mutex_deinit(&surf.lock);
    printf("PASS: %ux%u %s RGB888 offscreen regression (frames=%u)\n",
           (unsigned)width, (unsigned)height, expected_theme, (unsigned)info.frames);
    fflush(stdout);
}

/* Concurrent preview reader vs UI render/teardown stress test (P1-1). */
typedef struct {
    atomic_bool stop;
    atomic_uint reads;
    atomic_uint hits;
    xiaotai_signal_t done;
} preview_stress_t;

static void preview_reader_task(void *arg)
{
    preview_stress_t *st = arg;
    const size_t cap = 320U * 240U * 3U;
    uint8_t *buf = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 320U * 240U, 3U);
    assert(buf != NULL);
    while (!atomic_load(&st->stop)) {
        uint16_t w = 0, h = 0;
        if (xiaotai_ui_host_preview(0, &w, &h, buf, cap)) {
            assert(w == 320U && h == 240U);
            /* Touch first and last pixel to verify buffer validity under ASan. */
            volatile uint8_t sink = buf[0] ^ buf[cap - 1U];
            (void)sink;
            atomic_fetch_add(&st->hits, 1U);
        }
        atomic_fetch_add(&st->reads, 1U);
    }
    xiaotai_mem_free(buf);
    xiaotai_signal_give(&st->done);
    xiaotai_task_exit();
}

static void test_host_preview_concurrent_lifecycle(void)
{
    preview_stress_t st = {0};
    atomic_init(&st.stop, false);
    atomic_init(&st.reads, 0U);
    atomic_init(&st.hits, 0U);
    CHECK(xiaotai_signal_init(&st.done) == XIAOTAI_OK);

    xiaotai_task_t reader;
    const xiaotai_task_config_t cfg = {
        .name = "xt_prev_rd", .entry = preview_reader_task, .arg = &st,
        .stack_bytes = 8192U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 5, .core = -1,
    };
    CHECK(xiaotai_task_create(&cfg, &reader) == XIAOTAI_OK);

    static const xiaotai_view_t cycle_views[] = {
        {.kind = XIAOTAI_VIEW_HOME, .id = "c_home", .title = "小钛", .emotion = "happy"},
        {.kind = XIAOTAI_VIEW_TALK, .id = "c_talk", .title = "对话", .phase = XIAOTAI_TALK_SPEAKING,
         .text = "并发预览读取与销毁回归验证"},
        {.kind = XIAOTAI_VIEW_NOTICE, .id = "c_notice", .title = "状态", .text = "并发渲染正常"},
    };

    for (unsigned cycle = 0; cycle < 4U; ++cycle) {
        capture_surface_t surf = {
            .width = 320, .height = 240, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        };
        CHECK(xiaotai_mutex_init(&surf.lock) == XIAOTAI_OK);
        surf.rgb888 = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 320U * 240U, 3U);
        assert(surf.rgb888 != NULL);
        CHECK(xiaotai_signal_init(&s_sync) == XIAOTAI_OK);

        const xiaotai_ui_surface_t desc = {
            .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(desc),
            .width = 320, .height = 240,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
            .mode = XIAOTAI_UI_SURFACE_PARTIAL, .strip_rows = 32U,
            .ops = {.present = surf_present}, .ctx = &surf,
        };
        xiaotai_ui_reset();
        CHECK(xiaotai_ui_surface_register(&desc, NULL, NULL) == XIAOTAI_OK);

        static const xiaotai_module_t ui_mod = {
            .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start
        };
        static const xiaotai_application_t app = {.name = "stress_app", .init = xiaotai_engine_theme_lcd320_init};
        static const xiaotai_module_t *const mods[] = {&ui_mod};
        static const xiaotai_application_t *const apps[] = {&app};
        CHECK(xiaotai_framework_start(&(xiaotai_framework_config_t){
            .modules = mods, .module_count = 1, .applications = apps, .application_count = 1
        }) == XIAOTAI_OK);

        for (size_t i = 0; i < sizeof(cycle_views) / sizeof(cycle_views[0]); ++i) {
            show_and_settle(&surf, &cycle_views[i], true);
        }
        xiaotai_ui_reset();
        xiaotai_framework_reset();
        xiaotai_signal_deinit(&s_sync);
        xiaotai_mem_free(surf.rgb888);
        xiaotai_mutex_deinit(&surf.lock);
    }

    atomic_store(&st.stop, true);
    CHECK(xiaotai_signal_take(&st.done, 5000U));
    xiaotai_signal_deinit(&st.done);
    const unsigned reads = atomic_load(&st.reads);
    const unsigned hits = atomic_load(&st.hits);
    assert(reads > 0U && hits > 0U);
    printf("PASS: concurrent host_preview read/teardown stress (reads=%u hits=%u)\n", reads, hits);
    fflush(stdout);
}

/* Production routes 320x240 to lcd320. Also exercise the compact page
 * directly at this size without changing the theme selection contract. */
static void test_compact_ap(void)
{
    LV_FONT_DECLARE(ui_font_cn_18)
    LV_FONT_DECLARE(lcd_font_cn_26)
    lv_init();
    lv_display_t *display = lv_display_create(320, 240);
    cp_state_t state = {.width = 320, .height = 240, .unit = 240 * 256 / 448,
                        .text = &lcd_font_cn_26, .small = &ui_font_cn_18};
    cp_styles_init(&state);
    cp_layer_t page = {.s = &state, .root = lv_screen_active()};
    xiaotai_ui_layer_t layer = {.view = ap_view, .changed = UINT32_MAX};
    cp_build(&page, &layer);
    cp_update(&page, &layer, &(xiaotai_ui_scene_t){0});
    lv_obj_update_layout(page.root);
    CHECK(check_ap_geometry(state.height));
    lv_display_delete(display);
    for (size_t i = 0; i < page.item_count; ++i) cp_ctl_free(&page.item[i]);
    xiaotai_mem_free(page.item);
    cp_styles_reset(&state);
    lv_deinit();
}

static void test_caption_backplate(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(300, 480);
    cp_state_t state = {.small = LV_FONT_DEFAULT};
    cp_layer_t page = {.built = XIAOTAI_VIEW_TALK, .s = &state, .figure = lv_screen_active()};
    page.note = lv_obj_create(page.figure);
    lv_obj_set_size(page.note, 200, 60);
    page.text = lv_label_create(page.note);
    xiaotai_ui_layer_t layer = {.changed = XIAOTAI_CHANGED_TEXT,
                                .view = {.kind = XIAOTAI_VIEW_TALK, .text = "OK"}};
    const xiaotai_ui_scene_t scene = {0};
    cp_update(&page, &layer, &scene);
    assert(lv_obj_get_style_bg_opa(page.text, 0) == LV_OPA_70);
    layer.view.text = "\u200D\uFE0F\uFEFF";
    cp_update(&page, &layer, &scene);
    assert(!*lv_label_get_text(page.text));
    assert(lv_obj_get_style_bg_opa(page.text, 0) == LV_OPA_TRANSP);
    lv_display_delete(display);
    lv_deinit();
}

static void test_caption_arguments(void)
{
    char out[32] = "keep";
    lcd_format_caption(NULL, sizeof out, "OK", NULL);
    lcd_format_caption(out, 0, "OK", NULL);
    assert(!strcmp(out, "keep"));
    lcd_format_caption(out, sizeof out, NULL, NULL);
    assert(!*out);
    lcd_format_caption(out, sizeof out, "A\U00020000", NULL);
    assert(!strcmp(out, "A[U+20000]"));
}

int main(void)
{
    test_caption_backplate();
    test_compact_ap();
    test_caption_arguments();
    static const char *const servers[] = {"clock.fixture.invalid"};
    CHECK(xiaotai_clock_init(&(xiaotai_clock_config_t){.servers = servers, .server_count = 1}) == XIAOTAI_OK);
    xiaotai_ui_set_tz_offset_min(480);

    verify_resolution(320, 240, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD320_NAME, true);
    verify_resolution(300, 480, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(319, 400, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(320, 480, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(480, 320, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD480_NAME, true);
    verify_resolution(800, 480, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD480_NAME, true);
    verify_resolution(1024, 600, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD480_NAME, true);
    verify_resolution(368, 448, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(480, 480, XIAOTAI_UI_SURFACE_PIXEL_RGB565, "lcd480-square", true);
    verify_resolution(368, 448, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_LCD320_NAME, true);
    verify_resolution(360, 360, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    verify_resolution(300, 300, XIAOTAI_UI_SURFACE_PIXEL_RGB565, XIAOTAI_THEME_COMPACT_NAME, true);
    assert(!xiaotai_theme_compact.match(&(xiaotai_ui_surface_t){
        .width = 240, .height = 240, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565}));
    verify_resolution(128, 64, XIAOTAI_UI_SURFACE_PIXEL_MONO1_VLSB, "test_frame", false);
    test_host_preview_concurrent_lifecycle();
    return 0;
}
