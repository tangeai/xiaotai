// SPDX-License-Identifier: MIT
/* Layer-1 live status screen: pure state layout, RGB565 strip rendering, and
 * touch/key input mapping consuming ONLY common/framework/include/xiaotai/ui_contract.h. */
#include "live_screen.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "key_gesture.h"
#include "status_panel_cjk.h"
#include "status_panel_font.h"
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define LIVE_UI_TAG "live_ui"

#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U)
#define CELL_ROWS (STATUS_PANEL_GLYPH_ROWS + 1U)
#define CONTACTS_SHOWN 3U
#define VOLUME_STEP 10U

enum {
    BTN_NONE = 0,
    BTN_TAB0 = 1,
    BTN_OVERLAY_YES = 8,
    BTN_OVERLAY_NO = 9,
    BTN_AI_START = 16,
    BTN_AI_SUBMIT,
    BTN_AI_STOP,
    BTN_CALL0,
    BTN_CALL1,
    BTN_CALL2,
    BTN_MORE,
    BTN_HANGUP,
    BTN_ROOM_JOIN,
    BTN_ROOM_TALK,
    BTN_ROOM_LISTEN,
    BTN_ROOM_LEAVE,
    BTN_VOL_DOWN,
    BTN_VOL_UP,
    BTN_MUTE,
    BTN_VIEW,
    BTN_BIND_CONFIRM,
    BTN_BIND_CANCEL,
    BTN_BIND_RETRY,
    BTN_WECHAT_VIDEO,
    BTN_WECHAT_AUDIO,
    BTN_ABOUT,
    BTN_BACK_SETTINGS,
    BTN_OTA,
    BTN_SPACER
};

static void wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xF8U) << 8) | ((g & 0xFCU) << 3) | (b >> 3));
}

static uint16_t ink_color(uint8_t tone)
{
    switch (tone) {
    case XIAOTAI_LIVE_INK_GOOD: return rgb565(96, 224, 128);
    case XIAOTAI_LIVE_INK_BAD: return rgb565(255, 96, 80);
    case XIAOTAI_LIVE_INK_QUIET: return rgb565(140, 152, 176);
    default: return rgb565(232, 232, 232);
    }
}

static const uint8_t *ascii_glyph(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    unsigned index = (unsigned char)c - STATUS_PANEL_FIRST_CHAR;
    if ((unsigned char)c < STATUS_PANEL_FIRST_CHAR || index >= STATUS_PANEL_GLYPHS) {
        index = '?' - STATUS_PANEL_FIRST_CHAR;
    }
    return status_panel_font[index];
}

static bool point_in(const xiaotai_live_screen_area_t *r, uint16_t x, uint16_t y)
{
    return x >= r->x && x < (uint16_t)(r->x + r->width) &&
           y >= r->y && y < (uint16_t)(r->y + r->height);
}

static uint32_t next_utf8(const char **cursor)
{
    const unsigned char *p = (const unsigned char *)*cursor;
    uint32_t c = 0xFFFDU;
    unsigned n = 1U;
    if (p[0] < 0x80U) {
        c = p[0];
    } else if ((p[0] & 0xE0U) == 0xC0U && (p[1] & 0xC0U) == 0x80U) {
        c = ((uint32_t)(p[0] & 0x1FU) << 6) | (p[1] & 0x3FU);
        n = 2U;
    } else if ((p[0] & 0xF0U) == 0xE0U && (p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U) {
        c = ((uint32_t)(p[0] & 0x0FU) << 12) | ((uint32_t)(p[1] & 0x3FU) << 6) | (p[2] & 0x3FU);
        n = 3U;
    } else if ((p[0] & 0xF8U) == 0xF0U && (p[1] & 0xC0U) == 0x80U && (p[2] & 0xC0U) == 0x80U &&
               (p[3] & 0xC0U) == 0x80U) {
        c = 0x10000U;
        n = 4U;
    }
    *cursor += n;
    return c;
}

static bool compact_panel(const xiaotai_live_screen_config_t *cfg)
{
    return cfg->width == 128U && cfg->height == 64U;
}

static unsigned base_row(const xiaotai_live_screen_t *s)
{
    const unsigned ascii = STATUS_PANEL_GLYPH_ROWS * s->scale;
    return ascii > STATUS_PANEL_CJK_SIZE - 2U ? ascii : STATUS_PANEL_CJK_SIZE - 2U;
}

static unsigned text_height(const xiaotai_live_screen_t *s) { return base_row(s) + 2U; }

static unsigned char_advance(const xiaotai_live_screen_t *s, uint32_t c, unsigned *gap)
{
    if (c >= 0x80U && status_panel_cjk_glyph(c)) {
        *gap = 2U;
        return STATUS_PANEL_CJK_SIZE + 2U;
    }
    *gap = s->scale;
    return CELL_COLUMNS * s->scale;
}

static unsigned text_width(const xiaotai_live_screen_t *s, const char *text)
{
    if (!text || !text[0]) return 0U;
    unsigned width = 0U, gap = 0U;
    for (const char *c = text; *c;) width += char_advance(s, next_utf8(&c), &gap);
    return width - gap;
}

static size_t text_fit(const xiaotai_live_screen_t *s, const char *text, unsigned width)
{
    unsigned used = 0U, gap = 0U;
    const char *c = text;
    while (*c) {
        const char *at = c;
        const unsigned step = char_advance(s, next_utf8(&c), &gap);
        if (used + step - gap > width) return (size_t)(at - text);
        used += step;
    }
    return (size_t)(c - text);
}

typedef struct {
    uint32_t cjk, missing;
} glyph_count_t;

static void draw_text_row(const xiaotai_live_screen_t *s, uint16_t *row, const char *text, unsigned x0,
                          unsigned limit, unsigned y_in_text, uint16_t color, glyph_count_t *count, unsigned zoom)
{
    const unsigned scale = s->scale, base = base_row(s);
    const bool first = (y_in_text == 0U);
    y_in_text /= zoom;
    const unsigned ascii_top = compact_panel(&s->config) ? 0U : base - STATUS_PANEL_GLYPH_ROWS * scale;
    const unsigned cjk_top = base + 2U - STATUS_PANEL_CJK_SIZE;
    for (const char *c = text; *c && x0 < limit;) {
        const uint32_t code = next_utf8(&c);
        const uint8_t *cjk = code >= 0x80U ? status_panel_cjk_glyph(code) : NULL;
        unsigned gap = 0U;
        const unsigned step = char_advance(s, code, &gap);
        if (count && first && code >= 0x80U) {
            if (cjk) ++count->cjk;
            else ++count->missing;
        }
        if (cjk) {
            if (y_in_text >= cjk_top && y_in_text - cjk_top < STATUS_PANEL_CJK_SIZE) {
                const unsigned r = y_in_text - cjk_top;
                const unsigned bits = ((unsigned)cjk[2U * r] << 8) | cjk[2U * r + 1U];
                for (unsigned gx = 0U; bits && gx < STATUS_PANEL_CJK_SIZE; ++gx) {
                    if (!(bits & (0x8000U >> gx))) continue;
                    for (unsigned k = 0U; k < zoom; ++k) {
                        const unsigned px = x0 + gx * zoom + k;
                        if (px < limit) row[px] = color;
                    }
                }
            }
        } else if (y_in_text >= ascii_top && (y_in_text - ascii_top) / scale < STATUS_PANEL_GLYPH_ROWS) {
            const uint8_t bits = ascii_glyph(code < 0x80U ? (char)code : '?')[(y_in_text - ascii_top) / scale];
            for (unsigned gx = 0U; bits && gx < STATUS_PANEL_GLYPH_COLUMNS; ++gx) {
                if (!(bits & (0x10U >> gx))) continue;
                for (unsigned k = 0U; k < scale * zoom; ++k) {
                    const unsigned px = x0 + gx * scale * zoom + k;
                    if (px < limit) row[px] = color;
                }
            }
        }
        x0 += step * zoom;
    }
}

static void draw_box_row(const xiaotai_live_screen_t *s, uint16_t *row, const xiaotai_live_screen_area_t *r,
                         uint16_t y, uint16_t fill, const char *label, uint16_t color, glyph_count_t *count)
{
    if (y < r->y || y >= (uint16_t)(r->y + r->height)) return;
    for (unsigned x = r->x; x < (unsigned)r->x + r->width; ++x) row[x] = fill;
    const unsigned gh = text_height(s);
    const unsigned top = r->y + (r->height > gh ? (r->height - gh) / 2U : 0U);
    if (y < top || y >= top + gh || !label[0]) return;
    const unsigned tw = text_width(s, label);
    const unsigned left = r->x + (r->width > tw ? (r->width - tw) / 2U : 0U);
    draw_text_row(s, row, label, left, (unsigned)r->x + r->width, y - top, color, count, 1U);
}

static unsigned count_tabs(const xiaotai_live_screen_view_t *v)
{
    unsigned n = 0U;
    while (n < XIAOTAI_LIVE_SCREEN_TABS && v->tabs[n][0] != '\0') ++n;
    return n;
}

static unsigned count_buttons(const xiaotai_live_screen_view_t *v)
{
    unsigned n = 0U;
    for (unsigned i = 0U; i < XIAOTAI_LIVE_SCREEN_BUTTONS; ++i) {
        if (v->buttons[i].action != BTN_NONE) ++n;
    }
    return n;
}

static xiaotai_live_screen_area_t split_rect(const xiaotai_live_screen_area_t *parent, unsigned idx, unsigned total,
                                             uint16_t gap)
{
    const uint16_t w = (uint16_t)((parent->width - gap * (total > 1U ? total - 1U : 0U)) / total);
    return (xiaotai_live_screen_area_t){
        .x = (uint16_t)(parent->x + idx * (w + gap)),
        .y = parent->y,
        .width = w,
        .height = parent->height,
    };
}

enum { CALM = 1, SMILE, THINK, WIDE, TIRED, FOCUS };

static void render_eyes(const xiaotai_live_screen_t *s, const xiaotai_live_screen_view_t *v,
                        unsigned y, uint16_t *row, glyph_count_t *count)
{
    for (unsigned side = 0; side < 2; ++side) {
        unsigned left = side * 160;
        if (!v->eye) {
            for (unsigned i = 0; i < 3; ++i) {
                unsigned top = 36 + i * 34;
                if (y >= top && y < top + 26)
                    draw_text_row(s, row, v->lines[side * 3 + i].text, left + 6, left + 154,
                                  y - top, rgb565(232, 252, 255), count, 1);
            }
            continue;
        }
        int h = v->eye == WIDE ? 49 : v->eye == TIRED ? 10 : v->eye == THINK ? 24 : 36;
        int dy = (int)y - 80 + (v->eye == THINK ? 13 : 0);
        for (int dx = -30; dx <= 30; ++dx) {
            int arc = dy + 12 - dx * dx / 36;
            bool lit = dx * dx * h * h + dy * dy * 900 <= 900 * h * h;
            if (v->eye == SMILE) lit = arc >= -6 && arc <= 6;
            if (v->eye == FOCUS && dy < (side ? -dx : dx) / 2 - 10) lit = false;
            if (lit) row[(int)left + 80 + dx] = rgb565(64, 224, 244);
        }
    }
}

static void render_row(const xiaotai_live_screen_t *s, const xiaotai_live_screen_view_t *v, uint16_t y, uint16_t *row,
                       glyph_count_t *count)
{
    const uint16_t bg = rgb565(16, 24, 40);
    const uint16_t title_bg = rgb565(0, 112, 132);
    const uint16_t btn_bg = rgb565(52, 68, 96);
    const uint16_t btn_primary = rgb565(0, 150, 90);
    const uint16_t btn_dim = rgb565(32, 40, 56);
    const uint16_t tab_bg = rgb565(28, 38, 58);
    const uint16_t tab_sel = rgb565(0, 112, 132);
    const uint16_t ov_bg = rgb565(70, 40, 100);
    const uint16_t yes_bg = rgb565(0, 150, 90);
    const uint16_t no_bg = rgb565(190, 50, 50);
    const uint16_t white = rgb565(255, 255, 255);

    for (unsigned x = 0U; x < s->config.width; ++x) row[x] = bg;
    if (s->config.dual_eyes) {
        render_eyes(s, v, y, row, count);
        goto finish_row;
    }

    /* Title bar */
    if (y >= s->title_rect.y && y < (uint16_t)(s->title_rect.y + s->title_rect.height)) {
        for (unsigned x = 0U; x < s->config.width; ++x) row[x] = title_bg;
        const unsigned gh = text_height(s);
        const unsigned top = s->title_rect.y + (s->title_rect.height > gh ? (s->title_rect.height - gh) / 2U : 0U);
        if (y >= top && y < top + gh) {
            draw_text_row(s, row, v->title, 4U * s->scale, s->config.width - 4U * s->scale, y - top, white, count, 1U);
        }
    }

    /* Text lines */
    if (y >= s->lines_rect.y && y < (uint16_t)(s->lines_rect.y + s->lines_rect.height)) {
        const unsigned band = (y - s->lines_rect.y) / s->line_height;
        if (band < XIAOTAI_LIVE_SCREEN_LINES) {
            const xiaotai_live_screen_line_t *ln = &v->lines[band];
            if (band > 0U && v->lines[band - 1U].big && v->lines[band - 1U].text[0]) {
                const unsigned rel = (y - s->lines_rect.y) - (band - 1U) * s->line_height;
                const unsigned gh = text_height(s) * 2U;
                if (rel < gh) {
                    draw_text_row(s, row, v->lines[band - 1U].text, 4U * s->scale, s->config.width - 4U * s->scale,
                                  rel, ink_color(v->lines[band - 1U].ink), count, 2U);
                }
            } else if (ln->text[0]) {
                const unsigned zoom = ln->big ? 2U : 1U;
                const unsigned rel = (y - s->lines_rect.y) - band * s->line_height;
                const unsigned gh = text_height(s) * zoom;
                if (rel < gh) {
                    draw_text_row(s, row, ln->text, 4U * s->scale, s->config.width - 4U * s->scale, rel,
                                  ink_color(ln->ink), count, zoom);
                }
            }
        }
    }

    /* Action buttons */
    if (y >= s->row_rect.y && y < (uint16_t)(s->row_rect.y + s->row_rect.height)) {
        const unsigned nb = count_buttons(v);
        if (nb > 0U) {
            unsigned slot = 0U;
            for (unsigned i = 0U; i < XIAOTAI_LIVE_SCREEN_BUTTONS; ++i) {
                if (v->buttons[i].action == BTN_NONE) continue;
                const xiaotai_live_screen_area_t r = split_rect(&s->row_rect, slot++, nb, 4U);
                if (v->buttons[i].action == BTN_SPACER) continue;
                const uint16_t fill = v->buttons[i].disabled ? btn_dim
                                      : v->buttons[i].primary ? btn_primary
                                                              : btn_bg;
                const uint16_t fg = v->buttons[i].disabled ? ink_color(XIAOTAI_LIVE_INK_QUIET) : white;
                draw_box_row(s, row, &r, y, fill, v->buttons[i].label, fg, count);
            }
        }
    }

    /* Tab bar */
    if (y >= s->tabbar_rect.y && y < (uint16_t)(s->tabbar_rect.y + s->tabbar_rect.height)) {
        const unsigned nt = count_tabs(v);
        if (nt > 0U) {
            for (unsigned i = 0U; i < nt; ++i) {
                const xiaotai_live_screen_area_t r = split_rect(&s->tabbar_rect, i, nt, 2U);
                draw_box_row(s, row, &r, y, i == v->tab ? tab_sel : tab_bg, v->tabs[i], white, count);
            }
        }
    }

    /* Incoming call overlay */
    if (v->overlay && y >= s->overlay_rect.y && y < (uint16_t)(s->overlay_rect.y + s->overlay_rect.height)) {
        for (unsigned x = s->overlay_rect.x; x < (unsigned)s->overlay_rect.x + s->overlay_rect.width; ++x) {
            row[x] = ov_bg;
        }
        const uint16_t half_h = (uint16_t)(s->overlay_rect.height / 2U);
        const unsigned gh = text_height(s);
        const unsigned top = s->overlay_rect.y + (half_h > gh ? (half_h - gh) / 2U : 0U);
        if (y >= top && y < top + gh) {
            const unsigned tw = text_width(s, v->overlay_text);
            const unsigned left = s->overlay_rect.x +
                                  (s->overlay_rect.width > tw ? (s->overlay_rect.width - tw) / 2U : 0U);
            draw_text_row(s, row, v->overlay_text, left, (unsigned)s->overlay_rect.x + s->overlay_rect.width, y - top,
                          white, count, 1U);
        }
        const xiaotai_live_screen_area_t btn_band = {
            .x = (uint16_t)(s->overlay_rect.x + 8U),
            .y = (uint16_t)(s->overlay_rect.y + half_h + 4U),
            .width = (uint16_t)(s->overlay_rect.width - 16U),
            .height = (uint16_t)(s->overlay_rect.height - half_h - 10U),
        };
        const xiaotai_live_screen_area_t yes_r = split_rect(&btn_band, 0U, 2U, 8U);
        const xiaotai_live_screen_area_t no_r = split_rect(&btn_band, 1U, 2U, 8U);
        if (v->overlay_yes[0]) draw_box_row(s, row, &yes_r, y, yes_bg, v->overlay_yes, white, count);
        draw_box_row(s, row, &no_r, y, no_bg, v->overlay_no, white, count);
    }

finish_row:
    if (s->config.swap_bytes) {
        for (unsigned x = 0U; x < s->config.width; ++x) {
            row[x] = (uint16_t)((row[x] >> 8) | (row[x] << 8));
        }
    }
}

/* ringing stays set until the call talks (ui_contract.h). An incoming call can be answered or rejected only before
 * ANSWERING; from then on it can only be hung up. */
static bool call_answerable(const xiaotai_ui_call_t *call)
{
    return call->ringing != 0U && call->state <= XIAOTAI_UI_CALL_RINGING;
}

/* ------------------------------------------- pure snapshot -> view builder */

static const char *emotion_word(const char *emotion)
{
    static const char *const k_words[][2] = {
        {"happy", "开心"},   {"gentle", "温和"}, {"sad", "难过"},     {"angry", "生气"},   {"surprised", "惊讶"},
        {"calm", "平静"},    {"neutral", "平静"}, {"thinking", "思考"}, {"shy", "害羞"},    {"excited", "兴奋"},
        {"worried", "担心"}, {"sleepy", "困了"}, {"cool", "酷"},      {"loving", "喜爱"},  {"confused", "疑惑"},
        {"laughing", "大笑"}, {"relaxed", "放松"}, {"confident", "自信"},
    };
    for (size_t i = 0U; i < sizeof k_words / sizeof k_words[0]; ++i) {
        if (strcmp(emotion, k_words[i][0]) == 0) return k_words[i][1];
    }
    return emotion;
}

static void set_line(xiaotai_live_screen_view_t *v, unsigned i, uint8_t ink, const char *text)
{
    if (i >= XIAOTAI_LIVE_SCREEN_LINES) return;
    snprintf(v->lines[i].text, sizeof v->lines[i].text, "%s", text ? text : "");
    v->lines[i].ink = ink;
}

static void set_button(xiaotai_live_screen_view_t *v, unsigned i, const char *label, uint16_t action, bool primary,
                       bool disabled)
{
    if (i >= XIAOTAI_LIVE_SCREEN_BUTTONS) return;
    snprintf(v->buttons[i].label, sizeof v->buttons[i].label, "%s", label ? label : "");
    v->buttons[i].action = action;
    v->buttons[i].primary = primary;
    v->buttons[i].disabled = disabled;
}

static void wrap_lines(const xiaotai_live_screen_t *s, xiaotai_live_screen_view_t *v, unsigned first, unsigned count,
                       uint8_t ink, const char *text)
{
    const unsigned width = s->config.width - 8U * s->scale;
    for (unsigned i = 0U; i < count && first + i < XIAOTAI_LIVE_SCREEN_LINES && text && *text; ++i) {
        size_t n = text_fit(s, text, width);
        if (n == 0U) break;
        if (n > sizeof(v->lines[0].text) - 1U) n = sizeof(v->lines[0].text) - 1U;
        memcpy(v->lines[first + i].text, text, n);
        v->lines[first + i].text[n] = '\0';
        v->lines[first + i].ink = ink;
        text += n;
    }
}

static void label_of_contact(const char *name, unsigned n, char *out, size_t size)
{
    if (!name || !name[0]) {
        snprintf(out, size, "设备 %u", n + 1U);
        return;
    }
    size_t kept = 0U;
    while (name[kept]) {
        const unsigned char c = (unsigned char)name[kept];
        const size_t step = c < 0x80U ? 1U : (c & 0xE0U) == 0xC0U ? 2U : (c & 0xF0U) == 0xE0U ? 3U : 4U;
        if (kept + step > size - 1U) break;
        kept += step;
    }
    memcpy(out, name, kept);
    out[kept] = '\0';
}

/* Generation 0 has not started binding yet. */
static bool binding_cancelled(const xiaotai_ui_binding_t *binding)
{
    return binding->state == XIAOTAI_UI_UNBOUND && binding->generation != 0U;
}

static bool binding_is_foreground(const xiaotai_ui_binding_t *binding)
{
    const uint8_t state = binding->state;
    return state == XIAOTAI_UI_BIND_WAITING || state == XIAOTAI_UI_BIND_PENDING_CONFIRM ||
           state == XIAOTAI_UI_BIND_SAVING || state == XIAOTAI_UI_BIND_SAVE_FAILED ||
           state == XIAOTAI_UI_BIND_FAILED || binding_cancelled(binding);
}

static void build_setup_view(xiaotai_live_screen_view_t *v, const xiaotai_ui_snapshot_t *snap)
{
    char text[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    snprintf(v->title, sizeof v->title, "小钛 3.0  初次设置");
    snprintf(v->tabs[0], sizeof v->tabs[0], "1 连网");
    snprintf(v->tabs[1], sizeof v->tabs[1], "2 绑定");
    snprintf(v->tabs[2], sizeof v->tabs[2], "3 完成");
    v->tab = 0U;
    set_line(v, 0U, XIAOTAI_LIVE_INK_GOOD, "第 1 步：连接 Wi-Fi");
    set_line(v, 1U, XIAOTAI_LIVE_INK_PLAIN, "用手机连接这个热点：");
    set_line(v, 2U, XIAOTAI_LIVE_INK_PLAIN, snap->setup_name[0] ? snap->setup_name : "--");
    v->lines[2].big = true;
    const char *host = strstr(snap->setup_address, "://");
    const char *display_addr = host ? host + 3 : snap->setup_address;
    snprintf(text, sizeof text, "再用浏览器打开 %s", display_addr[0] ? display_addr : "--");
    set_line(v, 4U, XIAOTAI_LIVE_INK_PLAIN, text);
    const char *hint = "填好 Wi-Fi 名称和密码后提交";
    uint8_t ink = XIAOTAI_LIVE_INK_QUIET;
    switch ((xiaotai_ui_setup_state_t)snap->provisioning) {
    case XIAOTAI_UI_SETUP_CONNECTING:
        hint = "正在验证 Wi-Fi，请稍候";
        break;
    case XIAOTAI_UI_SETUP_REJECTED:
        hint = "连不上：请核对名称和密码再提交";
        ink = XIAOTAI_LIVE_INK_BAD;
        break;
    case XIAOTAI_UI_SETUP_SAVING:
        hint = "正在保存 Wi-Fi";
        break;
    case XIAOTAI_UI_SETUP_SAVE_FAILED:
        hint = "保存失败，正在重试";
        ink = XIAOTAI_LIVE_INK_BAD;
        break;
    case XIAOTAI_UI_SETUP_DONE:
        hint = "已保存，马上重启连网";
        ink = XIAOTAI_LIVE_INK_GOOD;
        break;
    default:
        break;
    }
    set_line(v, 5U, ink, hint);
}

static void build_binding_view(xiaotai_live_screen_view_t *v, const xiaotai_ui_snapshot_t *snap)
{
    snprintf(v->title, sizeof v->title, "小钛 3.0  初次设置");
    snprintf(v->tabs[0], sizeof v->tabs[0], "1 连网");
    snprintf(v->tabs[1], sizeof v->tabs[1], "2 绑定");
    snprintf(v->tabs[2], sizeof v->tabs[2], "3 完成");
    v->tab = 1U;
    set_line(v, 0U, XIAOTAI_LIVE_INK_GOOD, "第 2 步：绑定到你的账号");
    switch ((xiaotai_ui_bind_state_t)snap->binding.state) {
    case XIAOTAI_UI_BIND_WAITING:
        set_line(v, 1U, XIAOTAI_LIVE_INK_PLAIN, "在小钛小程序里输入绑定码：");
        set_line(v, 2U, XIAOTAI_LIVE_INK_PLAIN, snap->binding.code[0] ? snap->binding.code : "------");
        v->lines[2].big = true;
        set_line(v, 4U, XIAOTAI_LIVE_INK_QUIET, "等待在手机上确认...");
        set_button(v, 0U, "取消", BTN_BIND_CANCEL, false, false);
        break;
    case XIAOTAI_UI_BIND_PENDING_CONFIRM:
        set_line(v, 1U, XIAOTAI_LIVE_INK_GOOD, "收到绑定授权，请本人确认");
        set_line(v, 4U, XIAOTAI_LIVE_INK_PLAIN, "确认后将安全保存设备身份");
        set_button(v, 0U, "确认绑定", BTN_BIND_CONFIRM, true, false);
        set_button(v, 1U, "取消", BTN_BIND_CANCEL, false, false);
        break;
    case XIAOTAI_UI_BIND_SAVING:
        set_line(v, 1U, XIAOTAI_LIVE_INK_PLAIN, "正在保存身份，请勿断电");
        break;
    case XIAOTAI_UI_BIND_SAVE_FAILED:
        set_line(v, 1U, XIAOTAI_LIVE_INK_BAD, "保存失败，未激活身份");
        set_button(v, 0U, "重试", BTN_BIND_RETRY, true, false);
        break;
    case XIAOTAI_UI_UNBOUND:
        set_line(v, 1U, XIAOTAI_LIVE_INK_PLAIN, "已取消绑定");
        if (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY))
            set_button(v, 0U, "重试", BTN_BIND_RETRY, true, false);
        break;
    default:
        set_line(v, 1U, XIAOTAI_LIVE_INK_BAD, "绑定失败，请重试");
        set_button(v, 0U, "重试", BTN_BIND_RETRY, true, false);
        break;
    }
    set_line(v, 5U, XIAOTAI_LIVE_INK_QUIET, "请保持设备通电和联网");
}

static const char dial_failure[] = "呼叫失败，请检查网络";

/* The compact font has no wide glyphs. Keep the status legible even if a
 * display name or caption cannot be represented by the 5x7 character set. */
static bool compact_text(const char *text)
{
    for (; *text; ++text) {
        if ((*text < ' ' || *text > '_') && (*text < 'a' || *text > 'z')) return false;
    }
    return true;
}

static void build_compact_view(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap,
                               xiaotai_live_screen_view_t *v)
{
    snprintf(v->title, sizeof v->title, "XIAOTAI 3.0  %s",
             snap->no_memory ? "LOW MEM" : snap->online ? "ONLINE" : "OFFLINE");
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) {
        const char *status = "WI-FI SETUP";
        switch (snap->provisioning) {
        case XIAOTAI_UI_SETUP_CONNECTING: status = "WI-FI CONNECTING"; break;
        case XIAOTAI_UI_SETUP_REJECTED: status = "CHECK WI-FI SETTINGS"; break;
        case XIAOTAI_UI_SETUP_SAVING: status = "SAVING WI-FI"; break;
        case XIAOTAI_UI_SETUP_SAVE_FAILED: status = "SAVE FAILED - RETRY"; break;
        case XIAOTAI_UI_SETUP_DONE: status = "SAVED - RESTARTING"; break;
        default: break;
        }
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, status);
        if (compact_text(snap->setup_name)) wrap_lines(s, v, 1, 2, XIAOTAI_LIVE_INK_PLAIN, snap->setup_name);
        if (compact_text(snap->setup_address)) wrap_lines(s, v, 3, 3, XIAOTAI_LIVE_INK_PLAIN, snap->setup_address);
    } else if (binding_is_foreground(&snap->binding)) {
        const char *status = "BIND FAILED";
        switch (snap->binding.state) {
        case XIAOTAI_UI_UNBOUND: status = "BIND CANCELLED"; break;
        case XIAOTAI_UI_BIND_WAITING:
            status = "BIND CODE";
            set_line(v, 1, XIAOTAI_LIVE_INK_PLAIN, snap->binding.code[0] ? snap->binding.code : "------");
            break;
        case XIAOTAI_UI_BIND_PENDING_CONFIRM: status = "PRESS TO CONFIRM"; break;
        case XIAOTAI_UI_BIND_SAVING: status = "SAVING IDENTITY"; break;
        case XIAOTAI_UI_BIND_SAVE_FAILED: status = "BIND SAVE FAILED"; break;
        default: break;
        }
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, status);
    } else if (snap->call.ringing || snap->call.state != XIAOTAI_UI_CALL_IDLE) {
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, call_answerable(&snap->call) ? "INCOMING CALL" :
                 snap->call.state == XIAOTAI_UI_CALL_TALKING ? "IN CALL" : "CALL CONNECTING");
        if (compact_text(snap->call.peer)) wrap_lines(s, v, 1, 4, XIAOTAI_LIVE_INK_PLAIN, snap->call.peer);
    } else if (snap->room.state != XIAOTAI_UI_SESSION_IDLE) {
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, snap->ptt ? "ROOM TALK" : "ROOM");
        set_line(v, 1, XIAOTAI_LIVE_INK_PLAIN, snap->room_code);
    } else if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE ? "AI ACTIVE" :
                 snap->ai.state == XIAOTAI_UI_SESSION_ENDING ? "AI ENDING" : "AI CONNECTING");
        if (compact_text(snap->ai_text)) wrap_lines(s, v, 1, 5, XIAOTAI_LIVE_INK_PLAIN, snap->ai_text);
    } else {
        set_line(v, 0, XIAOTAI_LIVE_INK_PLAIN, snap->binding.state == XIAOTAI_UI_BOUND ? "BOUND" : "NOT BOUND");
        if (snap->resident) set_line(v, 1, XIAOTAI_LIVE_INK_PLAIN, "AI IDLE");
    }
}

static uint8_t eye_shape(const xiaotai_ui_snapshot_t *snap)
{
    static const struct { const char *tag; uint8_t shape; } tags[] = {
        {"neutral", CALM}, {"calm", CALM}, {"happy", SMILE}, {"laughing", SMILE},
        {"excited", SMILE}, {"loving", SMILE}, {"gentle", CALM}, {"relaxed", CALM},
        {"thinking", THINK}, {"confused", THINK}, {"worried", THINK}, {"sad", TIRED},
        {"sleepy", TIRED}, {"shy", TIRED}, {"surprised", WIDE}, {"cool", FOCUS},
        {"confident", FOCUS}, {"angry", FOCUS},
    };
    for (unsigned i = 0; i < sizeof tags / sizeof tags[0]; ++i)
        if (!strcmp(snap->ai_emotion, tags[i].tag)) return tags[i].shape;
    /* The snapshot exposes session state and captions, no separate speech phase. */
    if (snap->ai.state == XIAOTAI_UI_SESSION_CONNECTING) return THINK;
    if (snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE) return snap->ai_text[0] ? SMILE : WIDE;
    return CALM;
}

static void build_eye_view(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap,
                           xiaotai_live_screen_view_t *v)
{
    const char *status, *detail, *guide, *address = "";
    if (snap->provisioning) {
        switch (snap->provisioning) {
        case XIAOTAI_UI_SETUP_CONNECTING: status = "正在连接"; break;
        case XIAOTAI_UI_SETUP_REJECTED: status = "请核对密码"; break;
        case XIAOTAI_UI_SETUP_SAVING: status = "正在保存"; break;
        case XIAOTAI_UI_SETUP_SAVE_FAILED: status = "保存失败"; break;
        case XIAOTAI_UI_SETUP_DONE: status = "已保存"; break;
        default: status = "连接 Wi-Fi"; break;
        }
        detail = snap->setup_name;
        guide = "手机连接热点";
        address = snap->setup_address;
    } else if (binding_is_foreground(&snap->binding)) {
        status = "绑定设备";
        detail = "";
        switch (snap->binding.state) {
        case XIAOTAI_UI_UNBOUND: guide = "已取消绑定"; break;
        case XIAOTAI_UI_BIND_WAITING:
            detail = snap->binding.code;
            guide = "小程序输入绑定码";
            break;
        case XIAOTAI_UI_BIND_PENDING_CONFIRM: guide = "按键确认绑定"; break;
        case XIAOTAI_UI_BIND_SAVING: guide = "正在保存"; break;
        default: guide = "绑定失败"; break;
        }
    } else if (snap->call.ringing || snap->call.state != XIAOTAI_UI_CALL_IDLE) {
        const bool answerable = call_answerable(&snap->call);
        status = answerable ? "来电" : snap->call.ringing ? "正在接通" : "通话中";
        detail = snap->call.peer;
        guide = answerable ? "按键接听" : "按键挂断";
    } else {
        v->eye = eye_shape(snap);
        return;
    }
    const char *columns[] = {status, detail, guide, address};
    for (unsigned i = 0; i < 4; ++i) {
        const char *text = columns[i];
        const unsigned first = (i / 2) * 3 + i % 2;
        for (unsigned j = 0; j <= i % 2 && *text; ++j) {
            size_t n = text_fit(s, text, 148);
            snprintf(v->lines[first + j].text, sizeof v->lines[0].text, "%.*s", (int)n, text);
            text += n;
        }
    }
}

static xiaotai_err_t read_ota(xiaotai_ui_ota_snapshot_t *ota)
{
    ota->version = XIAOTAI_UI_OTA_SNAPSHOT_VERSION;
    ota->size = sizeof *ota;
    return xiaotai_ui_ota_snapshot(ota);
}

static uint8_t ota_action(const xiaotai_ui_ota_snapshot_t *ota)
{
    uint8_t action;
    switch (ota->stage) {
    case XIAOTAI_UI_OTA_IDLE:
    case XIAOTAI_UI_OTA_NO_UPDATE:
    case XIAOTAI_UI_OTA_CANCELLED:
    case XIAOTAI_UI_OTA_CONFIRMED: action = XIAOTAI_UI_OTA_CHECK; break;
    case XIAOTAI_UI_OTA_AVAILABLE:
        if (!ota->candidate_version[0]) return 0;
        action = XIAOTAI_UI_OTA_CONFIRM_INSTALL;
        break;
    case XIAOTAI_UI_OTA_DOWNLOADING: action = XIAOTAI_UI_OTA_CANCEL; break;
    case XIAOTAI_UI_OTA_FAILED: action = XIAOTAI_UI_OTA_RECHECK; break;
    default: return 0;
    }
    return ota->generation && ota->revision && (ota->actions & (UINT64_C(1) << action)) ? action : 0;
}

static const char *ota_status(const xiaotai_ui_ota_snapshot_t *ota, bool cn)
{
    static const char *const stages[][2] = {
        {"Ready", "待检查"}, {"Checking", "检查中"}, {"Up to date", "已是最新版本"},
        {"Update available", "发现新版本"}, {"Preparing", "准备中"}, {"Downloading", "下载中"},
        {"Verifying", "校验中"}, {"Installing", "安装中"}, {"Awaiting restart", "等待重启"},
        {"Trial boot", "试运行中"}, {"Success", "升级成功"}, {"Cancelled", "已取消"},
    };
    static const char *const failures[][2] = {
        {"Failed", "升级失败"}, {"Busy", "设备暂忙"}, {"Offline", "网络断开"},
        {"Data mismatch", "数据不符"}, {"Timeout", "请求超时"}, {"Transfer failed", "传输失败"},
        {"Write failed", "写入失败"}, {"Verify failed", "校验失败"}, {"Install failed", "安装失败"},
        {"Restart failed", "重启失败"}, {"Rolled back", "已回退"},
    };
    if (ota->stage < sizeof stages / sizeof stages[0]) return stages[ota->stage][cn];
    if (ota->stage == XIAOTAI_UI_OTA_FAILED && ota->failure < sizeof failures / sizeof failures[0])
        return failures[ota->failure][cn];
    return failures[0][cn];
}

static bool build_about(const xiaotai_live_screen_t *s, xiaotai_live_screen_view_t *v)
{
    /* poll is shared with keys. Only an actual touch on the Settings tab proves touch input. */
    if (!s->settings_touched || s->line_height < text_height(s)) return false;
    xiaotai_ui_ota_snapshot_t ota = {0};
    const xiaotai_err_t err = read_ota(&ota);
    if (err == XIAOTAI_ERR_NOT_SUPPORTED) return false;
    const bool cn = status_panel_cjk_present();
    if (!s->about) {
        v->ota_entry = !err;
        if (!err) set_line(v, 3, XIAOTAI_LIVE_INK_GOOD, cn ? "关于 / 升级 >" : "About / Update >");
        return false;
    }
    snprintf(v->title, sizeof v->title, "%s", cn ? "关于 / 升级" : "About / Update");
    if (!cn) {
        const char *tabs[] = {"AI", "Calls", "Room", "Settings"};
        for (unsigned i = 0; i < XIAOTAI_LIVE_SCREEN_TABS; ++i)
            snprintf(v->tabs[i], sizeof v->tabs[i], "%s", tabs[i]);
    }
    /* Fixed hit regions even when a request is pending or a snapshot is busy. */
    set_button(v, 0, "", BTN_SPACER, false, true);
    set_button(v, 1, cn ? "返回" : "Back", BTN_BACK_SETTINGS, false, false);
    set_button(v, 2, "", BTN_SPACER, false, true);
    const char *busy = cn ? "暂忙，请重试" : "Busy, retry";
    if (err) {
        set_line(v, 4, XIAOTAI_LIVE_INK_BAD, err == XIAOTAI_ERR_BUSY ? busy : (cn ? "读取失败" : "Read failed"));
        return true;
    }
    char text[64];
    snprintf(text, sizeof text, "%s %" PRIu32, cn ? "当前构建" : "Current build", ota.current_build_number);
    set_line(v, 0, XIAOTAI_LIVE_INK_QUIET, text);
    set_line(v, 1, XIAOTAI_LIVE_INK_PLAIN, ota.current_version);
    if (ota.candidate_version[0]) {
        snprintf(text, sizeof text, "%s %" PRIu32, cn ? "候选构建" : "New build", ota.candidate_build_number);
        set_line(v, 2, XIAOTAI_LIVE_INK_QUIET, text);
        set_line(v, 3, XIAOTAI_LIVE_INK_PLAIN, ota.candidate_version);
    }
    const char *status = ota_status(&ota, cn);
    if (ota.stage == XIAOTAI_UI_OTA_DOWNLOADING) {
        snprintf(text, sizeof text, "%s %u%%", status, (unsigned)ota.progress_percent);
        status = text;
    }
    set_line(v, 4, ota.stage == XIAOTAI_UI_OTA_FAILED ? XIAOTAI_LIVE_INK_BAD : XIAOTAI_LIVE_INK_PLAIN, status);
    if (s->ota_error && s->ota_error_generation == ota.generation)
        set_line(v, 5, XIAOTAI_LIVE_INK_BAD, s->ota_error == XIAOTAI_ERR_BUSY ? busy :
                 (cn ? "操作失败，请重试" : "Request failed, retry"));

    /* A second tap on Check must never install, nor a second Install tap cancel. */
    v->ota_action = ota.generation == s->ota_sent ? 0 : ota_action(&ota);
    const bool install = v->ota_action == XIAOTAI_UI_OTA_CONFIRM_INSTALL;
    if (v->ota_action) {
        v->ota_generation = ota.generation;
        const char *label = cn ? "检查更新" : "Check";
        if (install) label = cn ? "确认安装" : "Install";
        else if (v->ota_action == XIAOTAI_UI_OTA_CANCEL) label = cn ? "取消下载" : "Cancel";
        else if (v->ota_action == XIAOTAI_UI_OTA_RECHECK) label = cn ? "重新检查" : "Recheck";
        set_button(v, install ? 2 : 0, label, BTN_OTA, true, false);
    }
    return true;
}

static bool allowed(const xiaotai_ui_snapshot_t *snap, uint8_t intent)
{
    return intent && (snap->actions & (UINT64_C(1) << intent));
}

static bool panel_busy(const xiaotai_ui_snapshot_t *snap)
{
    return snap->ai.state != XIAOTAI_UI_SESSION_IDLE || snap->room.state != XIAOTAI_UI_SESSION_IDLE ||
           snap->view.state != XIAOTAI_UI_SESSION_IDLE ||
           (snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING);
}

static uint8_t device_dial(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap)
{
    if (!s->video_mode) return XIAOTAI_UI_DIAL;
    xiaotai_ui_video_view_t video = {0};
    if (xiaotai_ui_video_view(snap->revision, &video)) return 0;
    return video.duplex_mask ? XIAOTAI_UI_DEVICE_VIDEO_SENDRECV : XIAOTAI_UI_DEVICE_VIDEO_SENDONLY;
}

static bool room_touch_allowed(const xiaotai_ui_snapshot_t *snap, uint8_t action)
{
    if (!snap->room.generation || !(snap->actions & (UINT64_C(1) << action))) return false;
    if (action == XIAOTAI_UI_ROOM_LEAVE)
        return snap->room.state == XIAOTAI_UI_SESSION_ACTIVE || snap->room.state == XIAOTAI_UI_SESSION_CONNECTING;
    return snap->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
           action == (snap->ptt ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK);
}

static void build_view(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap,
                       xiaotai_live_screen_view_t *v)
{
    memset(v, 0, sizeof *v);
    if (s->config.dual_eyes) {
        build_eye_view(s, snap, v);
        return;
    }
    if (compact_panel(&s->config)) {
        build_compact_view(s, snap, v);
        return;
    }
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) {
        build_setup_view(v, snap);
        return;
    }
    if (binding_is_foreground(&snap->binding)) {
        build_binding_view(v, snap);
        return;
    }

    const bool ai_busy = snap->ai.state != XIAOTAI_UI_SESSION_IDLE;
    const bool room_busy = snap->room.state != XIAOTAI_UI_SESSION_IDLE;
    const bool view_busy = snap->view.state != XIAOTAI_UI_SESSION_IDLE;
    const bool call_busy = snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING;
    const bool busy = panel_busy(snap);

    snprintf(v->title, sizeof v->title, "小钛 3.0  %s",
             snap->no_memory ? "内存不足" : snap->online ? "在线" : "离线");
    snprintf(v->tabs[0], sizeof v->tabs[0], "AI 对话");
    snprintf(v->tabs[1], sizeof v->tabs[1], "联系人");
    snprintf(v->tabs[2], sizeof v->tabs[2], "对讲");
    snprintf(v->tabs[3], sizeof v->tabs[3], "设置");
    v->tab = s->page < XIAOTAI_LIVE_SCREEN_TABS ? s->page : 0U;

    char text[XIAOTAI_LIVE_SCREEN_TEXT_MAX];
    if (call_busy && !v->tab) v->tab = 1;
    if (v->tab == 0U) {
        const char *st = ai_busy ? (snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE ? "对话中" : "连接中") : "待命";
        if (ai_busy && snap->ai_emotion[0]) {
            snprintf(text, sizeof text, "AI：%s  情绪：%s", st, emotion_word(snap->ai_emotion));
        } else {
            snprintf(text, sizeof text, "AI：%s", st);
        }
        set_line(v, 0U, ai_busy ? XIAOTAI_LIVE_INK_GOOD : XIAOTAI_LIVE_INK_QUIET, text);
        if (snap->ai_text[0]) wrap_lines(s, v, 1U, 3U, XIAOTAI_LIVE_INK_PLAIN, snap->ai_text);
        else set_line(v, 1U, XIAOTAI_LIVE_INK_QUIET, "AI 的回答显示在这里");
        if (snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
            snprintf(text, sizeof text, "已对话 %u:%02u", (unsigned)(snap->ai.elapsed_s / 60U),
                     (unsigned)(snap->ai.elapsed_s % 60U));
            set_line(v, 4U, XIAOTAI_LIVE_INK_QUIET, text);
            set_line(v, 5U, XIAOTAI_LIVE_INK_QUIET, "说完后点「说完」，AI 马上回答");
        } else if (!ai_busy) {
            const bool ai_failed = snap->last_failures > s->ai_ack_failures;
            if (snap->no_memory && ai_failed) {
                snprintf(text, sizeof text, "会话失败次数 %u，内存不足", (unsigned)snap->last_failures);
                set_line(v, 4U, XIAOTAI_LIVE_INK_BAD, text);
            } else if (snap->no_memory) {
                set_line(v, 4U, XIAOTAI_LIVE_INK_BAD, "内存不足，请重试");
            } else if (ai_failed) {
                snprintf(text, sizeof text, "会话失败次数 %u，请检查网络", (unsigned)snap->last_failures);
                set_line(v, 4U, XIAOTAI_LIVE_INK_BAD, text);
            }
        }
        if (!busy) {
            set_button(v, 0U, "开始对话", BTN_AI_START, true, !allowed(snap, XIAOTAI_UI_AI_START));
            if (snap->contacts_generation) {
                xiaotai_ui_wechat_view_t wx = {0};
                if (!xiaotai_ui_wechat_view(snap->revision, &wx) && wx.guide)
                    set_line(v, 3U, XIAOTAI_LIVE_INK_BAD, "请用微信扫码，在小程序授权联系人");
                else if (s->dial_failed)
                    set_line(v, 0U, XIAOTAI_LIVE_INK_BAD, "呼叫失败，请稍后再拨");
                set_button(v, 1U, "微信视频", BTN_WECHAT_VIDEO, false, !allowed(snap, XIAOTAI_UI_WECHAT_VIDEO_DIAL));
                set_button(v, 2U, "微信语音", BTN_WECHAT_AUDIO, false, !allowed(snap, XIAOTAI_UI_WECHAT_AUDIO_DIAL));
            }
        } else if (ai_busy) {
            set_button(v, 0U, "说完", BTN_AI_SUBMIT, true, snap->ai.state != XIAOTAI_UI_SESSION_ACTIVE);
            set_button(v, 1U, "结束", BTN_AI_STOP, false, false);
        } else {
            set_button(v, 0U, "忙", BTN_AI_START, false, true);
        }
    } else if (v->tab == 1U) {
        if (call_busy) {
            char who[65];
            label_of_contact(snap->call.peer, 0U, who, sizeof who);
            snprintf(text, sizeof text, "%s：%s", snap->call.incoming ? "来电" : "去电", who);
            set_line(v, 0U, XIAOTAI_LIVE_INK_GOOD, text);
            const char *cst = snap->call.state == XIAOTAI_UI_CALL_TALKING      ? "通话中"
                              : snap->call.state == XIAOTAI_UI_CALL_ANSWERING  ? "接听中"
                              : snap->call.state == XIAOTAI_UI_CALL_CONNECTING ? "连接中"
                                                                               : "呼叫中";
            snprintf(text, sizeof text, "%s  %u:%02u", cst, (unsigned)(snap->call.talking_s / 60U),
                     (unsigned)(snap->call.talking_s % 60U));
            set_line(v, 1U, XIAOTAI_LIVE_INK_PLAIN, text);
            xiaotai_ui_video_view_t video = {0};
            (void)xiaotai_ui_video_view(snap->revision, &video);
            set_line(v, 2U, XIAOTAI_LIVE_INK_QUIET, !snap->call.video ? "语音通话" :
                     video.down_video ? "双向视频" : "单向视频");
            set_button(v, 0U, "挂断", BTN_HANGUP, true, false);
        } else {
            snprintf(text, sizeof text, "设备联系人（%s）", s->video_mode ? "视频呼叫" : "语音呼叫");
            set_line(v, 0U, XIAOTAI_LIVE_INK_QUIET, text);
            const char *failure = NULL;
            switch (snap->call.end_reason) {
            case XIAOTAI_UI_CLOUD_FAILED: failure = dial_failure; break;
            case XIAOTAI_UI_MEDIA_FAILED: failure = "音频启动失败"; break;
            case XIAOTAI_UI_HANDOVER_FAILED: failure = "通话切换失败"; break;
            case XIAOTAI_UI_PEER_REJECT: failure = "对方已拒接"; break;
            case XIAOTAI_UI_RING_TIMEOUT:
            case XIAOTAI_UI_ANSWER_TIMEOUT: failure = "呼叫超时"; break;
            default: break;
            }
            if (failure) set_line(v, 0U, XIAOTAI_LIVE_INK_BAD, failure);
            unsigned shown = 0U;
            if (snap->contacts_generation && snap->device_count) v->device_dial = device_dial(s, snap);
            const bool disabled = busy || !allowed(snap, v->device_dial);
            for (unsigned k = 0U; k < CONTACTS_SHOWN && snap->contacts_generation != 0U; ++k) {
                xiaotai_ui_contact_t c = {0};
                const uint16_t idx = (uint16_t)(s->contacts_from + k);
                if (xiaotai_ui_contact(snap->contacts_generation, idx, &c) != XIAOTAI_OK) break;
                char who[65];
                label_of_contact(c.name, idx, who, sizeof who);
                const bool online = c.online_known && c.online;
                snprintf(text, sizeof text, "%u  %s  %s", k + 1U, who, online ? "在线" : "");
                set_line(v, 1U + k, disabled ? XIAOTAI_LIVE_INK_QUIET :
                         online ? XIAOTAI_LIVE_INK_GOOD : XIAOTAI_LIVE_INK_PLAIN, text);
                char blabel[XIAOTAI_LIVE_SCREEN_LABEL_MAX];
                snprintf(blabel, sizeof blabel, "呼叫 %u", k + 1U);
                set_button(v, k, blabel, (uint16_t)(BTN_CALL0 + k), false, disabled);
                ++shown;
            }
            if (shown == 0U) {
                if (snap->contacts_generation == 0U) {
                    if (!snap->online) {
                        set_line(v, 1U, XIAOTAI_LIVE_INK_QUIET, "云端未在线，等待同步联系人");
                    } else if (!snap->resident) {
                        set_line(v, 1U, XIAOTAI_LIVE_INK_QUIET, "正在加载联系人...");
                    } else {
                        set_line(v, 1U, XIAOTAI_LIVE_INK_BAD, "联系人同步失败，正在重试");
                    }
                } else if (snap->device_count > 0U) {
                    set_line(v, 1U, XIAOTAI_LIVE_INK_QUIET, "正在刷新联系人...");
                } else {
                    set_line(v, 1U, XIAOTAI_LIVE_INK_QUIET, "暂无设备联系人");
                    if (snap->wechat_count > 0U) {
                        snprintf(text, sizeof text, "已同步 %u 位微信联系人", (unsigned)snap->wechat_count);
                        set_line(v, 2U, XIAOTAI_LIVE_INK_QUIET, text);
                    }
                }
            }
            if (snap->wechat_count > 0U) {
                snprintf(text, sizeof text, "仅列设备（另有 %u 位微信联系人）", (unsigned)snap->wechat_count);
                set_line(v, 5U, XIAOTAI_LIVE_INK_QUIET, text);
            } else {
                set_line(v, 5U, XIAOTAI_LIVE_INK_QUIET, "这里只列设备，不列微信联系人");
            }
            set_button(v, 3U, "更多/模式", BTN_MORE, false, false);
        }
    } else if (v->tab == 2U) {
        if (room_busy) {
            snprintf(text, sizeof text, "对讲房间 %s", snap->room_code);
            set_line(v, 0U, XIAOTAI_LIVE_INK_GOOD, text);
            set_line(v, 1U, snap->ptt ? XIAOTAI_LIVE_INK_GOOD : XIAOTAI_LIVE_INK_PLAIN,
                     snap->ptt ? "正在说话" : "收听中");
            if (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) {
                xiaotai_ui_room_password_t pw = {0};
                if (xiaotai_ui_room_password_local(snap->room.generation, &pw) == XIAOTAI_OK) {
                    snprintf(text, sizeof text, "房间口令 %s", pw.digits);
                    set_line(v, 2U, XIAOTAI_LIVE_INK_QUIET, text);
                }
                wipe_bytes(&pw, sizeof pw);
                unsigned row = 3;
                for (uint16_t i = 0; i < snap->room_members && row < 6; ++i) {
                    xiaotai_ui_room_member_t member;
                    if (xiaotai_ui_room_member(snap->revision, i, &member)) break;
                    if (!member.speaking) continue;
                    snprintf(text, sizeof text, "%s 正在说话", member.name);
                    set_line(v, row++, XIAOTAI_LIVE_INK_GOOD, text);
                }
            }
            v->room_generation = snap->room.generation;
            set_button(v, 0U, snap->ptt ? "停止说话" : "说话", snap->ptt ? BTN_ROOM_LISTEN : BTN_ROOM_TALK, true,
                       !room_touch_allowed(snap, snap->ptt ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK));
            set_button(v, 1U, "离开", BTN_ROOM_LEAVE, false, !room_touch_allowed(snap, XIAOTAI_UI_ROOM_LEAVE));
        } else {
            if (snap->room_code[0]) {
                snprintf(text, sizeof text, "对讲房间 %s", snap->room_code);
                set_line(v, 0U, XIAOTAI_LIVE_INK_QUIET, text);
            } else set_line(v, 0U, XIAOTAI_LIVE_INK_QUIET, "未在对讲房间");
            if (snap->last_failures) {
                snprintf(text, sizeof text, "会话失败次数 %u，请检查网络", (unsigned)snap->last_failures);
                set_line(v, 1U, XIAOTAI_LIVE_INK_BAD, text);
            }
            set_button(v, 0U, "加入房间", BTN_ROOM_JOIN, true, busy || !allowed(snap, XIAOTAI_UI_ROOM_JOIN));
        }
    } else if (!build_about(s, v)) {
        snprintf(text, sizeof text, "音量 %u%%%s", (unsigned)snap->volume_percent,
                 snap->muted ? "（已静音）" : "");
        set_line(v, 0U, snap->muted ? XIAOTAI_LIVE_INK_QUIET : XIAOTAI_LIVE_INK_PLAIN, text);
        if (!view_busy) snprintf(text, sizeof text, "实时查看：未开放");
        else if (snap->view.state == XIAOTAI_UI_SESSION_ACTIVE) {
            snprintf(text, sizeof text, "实时查看：正在被查看 %u:%02u", (unsigned)(snap->view.elapsed_s / 60U),
                     (unsigned)(snap->view.elapsed_s % 60U));
        } else {
            snprintf(text, sizeof text, "实时查看：已开放，等待查看");
        }
        set_line(v, 1U, view_busy ? XIAOTAI_LIVE_INK_GOOD : XIAOTAI_LIVE_INK_QUIET, text);
        set_line(v, 2U, snap->online ? XIAOTAI_LIVE_INK_GOOD : XIAOTAI_LIVE_INK_BAD,
                 snap->online ? "云端 在线" : "云端 离线");
        const bool output = allowed(snap, XIAOTAI_UI_SET_OUTPUT);
        set_button(v, 0U, "音量-", BTN_VOL_DOWN, false, !output || snap->muted || snap->volume_percent == 0U);
        set_button(v, 1U, "音量+", BTN_VOL_UP, false, !output || snap->muted || snap->volume_percent >= 100U);
        set_button(v, 2U, snap->muted ? "取消静音" : "静音", BTN_MUTE, snap->muted != 0U, !output);
        set_button(v, 3U, view_busy ? "关闭查看" : "开放查看", BTN_VIEW, view_busy,
                   view_busy ? !snap->view.generation || !allowed(snap, XIAOTAI_UI_VIEW_CLOSE)
                             : busy || !allowed(snap, XIAOTAI_UI_VIEW_OPEN));
    }

    if (snap->call.ringing != 0U) {
        v->overlay = true;
        const bool answerable = call_answerable(&snap->call);
        if (snap->call.peer[0]) snprintf(v->overlay_text, sizeof v->overlay_text, "%s：%s",
                                         answerable ? "来电" : "正在接通", snap->call.peer);
        else snprintf(v->overlay_text, sizeof v->overlay_text, "%s", answerable ? "设备来电" : "正在接通");
        if (answerable) snprintf(v->overlay_yes, sizeof v->overlay_yes, "接听");
        snprintf(v->overlay_no, sizeof v->overlay_no, "%s", answerable ? "拒接" : "挂断");
    }
}

/* area is the place of 挂断, 拒接 or a button in the row, when one of them was hit. */
static uint16_t shown_action(const xiaotai_live_screen_t *s, uint16_t x, uint16_t y, xiaotai_live_screen_area_t *area)
{
    const xiaotai_live_screen_view_t *v = &s->shown;
    *area = s->row_rect;
    if (v->overlay) {
        const bool answerable = v->overlay_yes[0] != '\0';
        if (!point_in(&s->overlay_rect, x, y)) {
            /* The call page behind has 挂断 as its only button, and the overlay may leave it in sight. */
            return !answerable && v->buttons[0].action == BTN_HANGUP && point_in(&s->row_rect, x, y) ? BTN_HANGUP
                                                                                                     : BTN_NONE;
        }
        const uint16_t half_h = (uint16_t)(s->overlay_rect.height / 2U);
        const xiaotai_live_screen_area_t btn_band = {
            .x = (uint16_t)(s->overlay_rect.x + 8U),
            .y = (uint16_t)(s->overlay_rect.y + half_h + 4U),
            .width = (uint16_t)(s->overlay_rect.width - 16U),
            .height = (uint16_t)(s->overlay_rect.height - half_h - 10U),
        };
        const xiaotai_live_screen_area_t yes_r = split_rect(&btn_band, 0U, 2U, 8U);
        const xiaotai_live_screen_area_t no_r = split_rect(&btn_band, 1U, 2U, 8U);
        *area = no_r;
        /* The place of 接听 stays empty, so a second tap there cannot end the call it just answered. */
        if (point_in(&yes_r, x, y)) return answerable ? BTN_OVERLAY_YES : BTN_NONE;
        if (point_in(&no_r, x, y)) return answerable ? BTN_OVERLAY_NO : BTN_HANGUP;
        return BTN_NONE;
    }
    if (v->ota_entry && point_in(&s->lines_rect, x, y)) {
        /* The next settings line is empty. Keep the touch target at least
         * as tall as the button row even on a short landscape display. */
        const uint16_t height = s->line_height < s->row_rect.height ? s->row_rect.height : s->line_height;
        const xiaotai_live_screen_area_t entry = {
            .x = s->lines_rect.x, .y = (uint16_t)(s->lines_rect.y + 3U * s->line_height),
            .width = s->lines_rect.width, .height = height,
        };
        if (point_in(&entry, x, y)) {
            *area = entry;
            return BTN_ABOUT;
        }
    }
    if (v->tab == 1U && point_in(&s->lines_rect, x, y)) {
        unsigned band = (y - s->lines_rect.y) / s->line_height;
        if (band && band <= CONTACTS_SHOWN) {
            unsigned k = band - 1U;
            if (v->buttons[k].action == BTN_CALL0 + k && !v->buttons[k].disabled)
                return v->buttons[k].action;
        }
    }
    if (point_in(&s->row_rect, x, y)) {
        const unsigned nb = count_buttons(v);
        unsigned slot = 0U;
        for (unsigned i = 0U; i < XIAOTAI_LIVE_SCREEN_BUTTONS; ++i) {
            if (v->buttons[i].action == BTN_NONE) continue;
            *area = split_rect(&s->row_rect, slot++, nb, 4U);
            if (point_in(area, x, y)) return v->buttons[i].disabled ? BTN_NONE : v->buttons[i].action;
        }
    }
    if (point_in(&s->tabbar_rect, x, y)) {
        const unsigned nt = count_tabs(v);
        for (unsigned i = 0U; i < nt; ++i) {
            const xiaotai_live_screen_area_t r = split_rect(&s->tabbar_rect, i, nt, 2U);
            if (point_in(&r, x, y)) return (uint16_t)(BTN_TAB0 + i);
        }
    }
    return BTN_NONE;
}

static xiaotai_err_t post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = (uint8_t)action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    return xiaotai_ui_post(&req);
}

static uint32_t monotonic_now_ms(void);

/* When a call or a talk with 小钛 ends, other buttons come out where 挂断 or 结束 was, and the key that ended it means
 * something else. The rest of a hasty double press must not dial or start 小钛: until a double-click window after the
 * old page is gone, the same button or key does nothing in standby. Everything else acts at once, and a new call takes
 * every press. */
#define ENDED_PAGE_WAIT_MS 2000U
static struct {
    uint64_t generation;             /* what the user ended; 0: nothing to watch */
    bool ai;                         /* a talk with 小钛, not a call */
    uint32_t key;                    /* the pressed edge of the key that ended it, */
    xiaotai_live_screen_area_t area; /* or the button that was touched */
    bool gone;                       /* since gone_ms */
    uint32_t over_ms, gone_ms;
} s_ui_ended;

static xiaotai_err_t end_by_user(uint8_t action, uint64_t generation, uint32_t key,
                                 const xiaotai_live_screen_area_t *area)
{
    const xiaotai_err_t err = post_action(action, generation, 0U, 0U);
    if (err == XIAOTAI_OK) {
        memset(&s_ui_ended, 0, sizeof s_ui_ended);
        s_ui_ended.generation = generation;
        s_ui_ended.ai = action == XIAOTAI_UI_AI_STOP;
        s_ui_ended.key = key;
        if (area) s_ui_ended.area = *area;
        s_ui_ended.over_ms = monotonic_now_ms();
    }
    return err;
}

/* A dropped press starts the window again, for a user who keeps pressing. */
static bool drop_second_press(const xiaotai_ui_snapshot_t *snap)
{
    if (s_ui_ended.generation == 0U || snap->call.state != XIAOTAI_UI_CALL_IDLE ||
        (s_ui_ended.ai && snap->ai.state != XIAOTAI_UI_SESSION_IDLE)) {
        return false;
    }
    s_ui_ended.gone = false;
    return true;
}

/* The key edges that count. In a room the key is the microphone and keeps working. */
static uint32_t drop_second_key(const xiaotai_ui_snapshot_t *snap, uint32_t keys)
{
    const uint32_t second = keys & s_ui_ended.key;
    if (second == 0U || snap->room.state != XIAOTAI_UI_SESSION_IDLE || !drop_second_press(snap)) return keys;
    return keys & ~second;
}

static xiaotai_err_t release_room_mic_for_leave(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap);
static xiaotai_err_t release_room_mic_for_leave_fresh(xiaotai_live_screen_t *screen);
static void suppress_combo_rescue_on_page_switch(void);

/* ------------------------------------------- borrowed live video rendering */

typedef struct {
    uint16_t src_w, src_h;
    uint16_t rot_w, rot_h;
    uint16_t dst_x, dst_y, dst_w, dst_h;
    uint8_t rot_steps;
    bool need_swap;
} video_layout_t;

static bool call_video_display_eligible(const xiaotai_live_screen_t *s, const xiaotai_ui_snapshot_t *snap)
{
    if (!s || !snap) return false;
    if (s->config.dual_eyes || compact_panel(&s->config)) return false;
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF || binding_is_foreground(&snap->binding)) return false;
    if (snap->call.ringing != 0U || snap->call.state != XIAOTAI_UI_CALL_TALKING) return false;
    if (snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV ||
        snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY) {
        return true;
    }
    return snap->call_video_dir == XIAOTAI_UI_CALL_VIDEO_NONE && snap->call.video != 0U;
}

static bool video_frame_valid(const xiaotai_live_video_frame_t *frame)
{
    if (!frame || !frame->pixels || frame->width == 0U || frame->height == 0U) return false;
    if (frame->sequence == 0U) return false;
    if ((frame->stride_bytes & 1U) != 0U) return false;
    const uint64_t min_stride = (uint64_t)frame->width * 2ULL;
    if ((uint64_t)frame->stride_bytes < min_stride) return false;
    const uint64_t required = (uint64_t)frame->height * (uint64_t)frame->stride_bytes;
    return required > 0ULL && required <= (uint64_t)frame->size;
}

static video_layout_t compute_video_layout(const xiaotai_live_screen_t *s,
                                           const xiaotai_live_video_frame_t *frame,
                                           uint8_t rot_steps)
{
    const uint16_t sw = s->config.width;
    const uint16_t sh = s->config.height;
    const uint16_t src_w = frame->width;
    const uint16_t src_h = frame->height;
    const bool swapped = (rot_steps == 1U || rot_steps == 3U);
    const uint16_t rot_w = swapped ? src_h : src_w;
    const uint16_t rot_h = swapped ? src_w : src_h;

    uint16_t dst_w = rot_w;
    uint16_t dst_h = rot_h;
    if (rot_w > sw || rot_h > sh) {
        if ((uint64_t)rot_w * (uint64_t)sh >= (uint64_t)rot_h * (uint64_t)sw) {
            dst_w = sw;
            dst_h = (uint16_t)(((uint64_t)rot_h * (uint64_t)sw) / (uint64_t)rot_w);
        } else {
            dst_h = sh;
            dst_w = (uint16_t)(((uint64_t)rot_w * (uint64_t)sh) / (uint64_t)rot_h);
        }
        if (dst_w == 0U) dst_w = 1U;
        if (dst_h == 0U) dst_h = 1U;
    }

    return (video_layout_t){
        .src_w = src_w,
        .src_h = src_h,
        .rot_w = rot_w,
        .rot_h = rot_h,
        .dst_x = (uint16_t)((sw - dst_w) / 2U),
        .dst_y = (uint16_t)((sh - dst_h) / 2U),
        .dst_w = dst_w,
        .dst_h = dst_h,
        .rot_steps = rot_steps,
        .need_swap = (frame->swap_bytes != s->config.swap_bytes),
    };
}

static void render_video_row(const xiaotai_live_screen_t *s, const xiaotai_live_video_frame_t *frame,
                             const video_layout_t *L, uint16_t y, uint16_t *row)
{
    const uint16_t sw = s->config.width;
    memset(row, 0, (size_t)sw * sizeof(uint16_t));
    if (y < L->dst_y || y >= (uint16_t)(L->dst_y + L->dst_h)) return;

    const uint32_t local_y = (uint32_t)(y - L->dst_y);
    const uint32_t ry = (L->dst_h == L->rot_h)
                            ? local_y
                            : (uint32_t)(((uint64_t)local_y * (uint64_t)L->rot_h) / (uint64_t)L->dst_h);

    if (L->rot_steps == 0U && L->dst_w == L->rot_w && !L->need_swap) {
        const uint8_t *src_row = frame->pixels + (size_t)ry * (size_t)frame->stride_bytes;
        memcpy(row + L->dst_x, src_row, (size_t)L->dst_w * sizeof(uint16_t));
        return;
    }

    for (uint16_t lx = 0U; lx < L->dst_w; ++lx) {
        const uint32_t rx = (L->dst_w == L->rot_w)
                                ? (uint32_t)lx
                                : (uint32_t)(((uint64_t)lx * (uint64_t)L->rot_w) / (uint64_t)L->dst_w);
        uint32_t sx = 0U;
        uint32_t sy = 0U;
        switch (L->rot_steps) {
        case 1U:
            sx = ry;
            sy = (uint32_t)(L->src_h - 1U) - rx;
            break;
        case 2U:
            sx = (uint32_t)(L->src_w - 1U) - rx;
            sy = (uint32_t)(L->src_h - 1U) - ry;
            break;
        case 3U:
            sx = (uint32_t)(L->src_w - 1U) - ry;
            sy = rx;
            break;
        default:
            sx = rx;
            sy = ry;
            break;
        }
        const uint8_t *p = frame->pixels + (size_t)sy * (size_t)frame->stride_bytes + (size_t)sx * 2U;
        uint16_t px = 0U;
        memcpy(&px, p, sizeof(px));
        if (L->need_swap) {
            px = (uint16_t)((px >> 8) | (px << 8));
        }
        row[L->dst_x + lx] = px;
    }
}

static xiaotai_err_t present_video_frame(xiaotai_live_screen_t *screen,
                                         const xiaotai_live_video_frame_t *frame,
                                         uint8_t rot_steps)
{
    const video_layout_t layout = compute_video_layout(screen, frame, rot_steps);
    uint16_t y = 0U;
    while (y < screen->config.height) {
        uint16_t rows = screen->config.strip_rows;
        if ((uint32_t)y + (uint32_t)rows > (uint32_t)screen->config.height) {
            rows = (uint16_t)(screen->config.height - y);
        }
        for (uint16_t r = 0U; r < rows; ++r) {
            render_video_row(screen, frame, &layout, (uint16_t)(y + r),
                             screen->config.strip + (size_t)r * screen->config.width);
        }
        const xiaotai_live_screen_area_t area = {0U, y, screen->config.width, rows};
        const xiaotai_err_t err = screen->config.present(&area, screen->config.strip, screen->config.ctx);
        ++screen->presents;
        if (err != XIAOTAI_OK) {
            ++screen->failures;
            return err;
        }
        y = (uint16_t)(y + rows);
    }
    return XIAOTAI_OK;
}

/* ------------------------------------------------------------- public API */

xiaotai_err_t xiaotai_live_screen_init(xiaotai_live_screen_t *screen, const xiaotai_live_screen_config_t *config)
{
    if (!screen || !config || !config->strip || !config->present || config->strip_rows == 0U ||
        (!compact_panel(config) && (config->width < 240U || config->height < 160U))) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    memset(screen, 0, sizeof *screen);
    screen->config = *config;
    screen->config.dual_eyes = config->dual_eyes && config->width == 320 && config->height == 160;
    screen->scale = config->width >= 360U ? 2U : 1U;
    if (compact_panel(config)) {
        /* Text only: keep the existing strip renderer and key dispatch.
         * No tab, touch target or overlay geometry on this panel. */
        screen->line_height = CELL_ROWS + 1U;
        const uint16_t body = XIAOTAI_LIVE_SCREEN_LINES * screen->line_height;
        const uint16_t title = (uint16_t)(config->height - body);
        screen->title_rect = (xiaotai_live_screen_area_t){0U, 0U, config->width, title};
        screen->lines_rect = (xiaotai_live_screen_area_t){0U, title, config->width, body};
        screen->dirty = true;
        return XIAOTAI_OK;
    }
    const uint16_t title_h = (uint16_t)(text_height(screen) + 12U);
    const uint16_t tab_h = (uint16_t)(text_height(screen) + 18U);
    const uint16_t row_h = (uint16_t)(text_height(screen) + 20U);
    const uint16_t body_h = (uint16_t)(config->height - title_h - tab_h - row_h - 12U);
    screen->line_height = (uint16_t)(body_h / XIAOTAI_LIVE_SCREEN_LINES);
    if (screen->line_height == 0U) screen->line_height = 16U;

    screen->title_rect = (xiaotai_live_screen_area_t){0U, 0U, config->width, title_h};
    screen->lines_rect = (xiaotai_live_screen_area_t){0U, (uint16_t)(title_h + 4U), config->width, body_h};
    screen->row_rect = (xiaotai_live_screen_area_t){
        4U, (uint16_t)(config->height - tab_h - row_h - 4U), (uint16_t)(config->width - 8U), row_h};
    screen->tabbar_rect = (xiaotai_live_screen_area_t){0U, (uint16_t)(config->height - tab_h), config->width, tab_h};
    const uint16_t ov_h = (uint16_t)(config->height / 2U);
    screen->overlay_rect = (xiaotai_live_screen_area_t){
        (uint16_t)(config->width / 10U),
        (uint16_t)((config->height - ov_h) / 2U),
        (uint16_t)(config->width - 2U * (config->width / 10U)),
        ov_h,
    };
    screen->dirty = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw_snapshot(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                                bool *painted)
{
    if (painted) *painted = false;
    if (!screen || !snap || !screen->config.present || !screen->config.strip) return XIAOTAI_ERR_INVALID_ARG;

    if (snap->contacts_generation != screen->last_snapshot.contacts_generation ||
        (snap->device_count > 0U && screen->contacts_from >= snap->device_count)) {
        /* Identical home buttons can target a different contact after refresh. */
        if (!screen->page) screen->drawn = false;
        screen->contacts_from = 0U;
        screen->held_dial = BTN_NONE;
    }

    if (screen->page || snap->call.state != XIAOTAI_UI_CALL_IDLE || snap->ai.state ||
        snap->room.state || snap->view.state || !snap->contacts_generation)
        screen->dial_failed = false;
    else if (snap->call.generation != screen->last_snapshot.call.generation ||
             snap->call.end_reason != screen->last_snapshot.call.end_reason)
        screen->dial_failed = snap->call.generation && snap->call.end_reason == XIAOTAI_UI_CLOUD_FAILED;

    if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE ||
        (screen->room_mic_latched && snap->room.generation != screen->room_mic_latched_gen)) {
        screen->room_mic_latched = false;
        screen->room_mic_saw_ptt = false;
        screen->room_mic_latched_gen = 0U;
    } else if (screen->room_mic_latched) {
        if (snap->ptt != 0U) {
            screen->room_mic_saw_ptt = true;
        } else if (screen->room_mic_saw_ptt) {
            screen->room_mic_latched = false;
            screen->room_mic_saw_ptt = false;
            screen->room_mic_latched_gen = 0U;
        }
    }

    if (screen->page == 2U && snap->room.state == XIAOTAI_UI_SESSION_ACTIVE &&
        (snap->ptt != 0U || screen->room_mic_latched) &&
        (snap->provisioning != XIAOTAI_UI_SETUP_OFF || binding_is_foreground(&snap->binding) ||
         (snap->call.state != XIAOTAI_UI_CALL_IDLE && snap->call.state != XIAOTAI_UI_CALL_RINGING))) {
        (void)release_room_mic_for_leave(screen, snap);
    }

    if (snap->ai.state == XIAOTAI_UI_SESSION_ACTIVE || snap->last_failures < screen->ai_ack_failures) {
        screen->ai_ack_failures = snap->last_failures;
    }

    xiaotai_live_screen_view_t view;
    build_view(screen, snap, &view);
    if (screen->about && view.buttons[1].action != BTN_BACK_SETTINGS) screen->about = false;
    /* Progress may advance faster than a strip display can finish a frame.
     * Coalesce only percentage changes for the same cancellation opportunity. */
    if (screen->in_progress && view.ota_action == XIAOTAI_UI_OTA_CANCEL &&
        screen->pending_view.ota_generation == view.ota_generation &&
        screen->pending_view.ota_action == view.ota_action)
        view.lines[4] = screen->pending_view.lines[4];
    screen->last_snapshot = *snap;

    xiaotai_live_video_source_t vsrc = {0};
    const bool video_eligible = call_video_display_eligible(screen, snap) &&
                                xiaotai_live_video_ui_installed(&vsrc) &&
                                vsrc.acquire != NULL && vsrc.release != NULL;
    if (video_eligible) {
        /* Single source of truth for call video rotation: snap->call_video_rotation
         * (0..3 clockwise 90-degree steps); frame.rotation_deg is never summed. */
        const uint8_t rot_steps = (uint8_t)(snap->call_video_rotation & 3U);
        const uint32_t query_seq =
            (screen->video_active && rot_steps == screen->video_last_rotation) ? screen->video_last_seq : 0U;
        xiaotai_live_video_frame_t frame = {0};
        if (vsrc.acquire(vsrc.ctx, query_seq, &frame)) {
            if (!video_frame_valid(&frame)) {
                vsrc.release(vsrc.ctx, &frame);
                if (screen->video_active) {
                    wipe_bytes(&view, sizeof view);
                    return XIAOTAI_OK;
                }
            } else {
                const xiaotai_err_t verr = present_video_frame(screen, &frame, rot_steps);
                vsrc.release(vsrc.ctx, &frame);
                if (verr != XIAOTAI_OK) {
                    wipe_bytes(&view, sizeof view);
                    return verr;
                }
                screen->video_active = true;
                screen->video_last_seq = frame.sequence;
                screen->video_last_rotation = rot_steps;
                screen->shown = view;
                wipe_bytes(&view, sizeof view);
                wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
                screen->in_progress = false;
                screen->resume_y = 0U;
                screen->pending_cjk = 0U;
                screen->pending_missing = 0U;
                screen->dirty = false;
                screen->drawn = true;
                ++screen->draws;
                if (painted) *painted = true;
                return XIAOTAI_OK;
            }
        } else if (screen->video_active) {
            if (rot_steps == screen->video_last_rotation) {
                screen->shown = view;
                wipe_bytes(&view, sizeof view);
                return XIAOTAI_OK;
            }
            screen->video_active = false;
            screen->video_last_seq = 0U;
            screen->video_last_rotation = 0U;
            screen->dirty = true;
            screen->in_progress = false;
            screen->resume_y = 0U;
        }
    } else if (screen->video_active) {
        /* Leaving active video call: immediately reset sequence and force UI redraw. */
        screen->video_active = false;
        screen->video_last_seq = 0U;
        screen->video_last_rotation = 0U;
        screen->dirty = true;
        screen->in_progress = false;
        screen->resume_y = 0U;
    }

    if (screen->drawn && !screen->dirty && !screen->in_progress && memcmp(&view, &screen->shown, sizeof view) == 0) {
        wipe_bytes(&view, sizeof view);
        return XIAOTAI_OK;
    }

    uint16_t y = 0U;
    glyph_count_t gc = {0};
    if (screen->in_progress && screen->resume_y < screen->config.height &&
        memcmp(&view, &screen->pending_view, sizeof view) == 0) {
        y = screen->resume_y;
        gc.cjk = screen->pending_cjk;
        gc.missing = screen->pending_missing;
    } else {
        screen->pending_view = view;
        screen->in_progress = true;
        screen->resume_y = 0U;
        screen->pending_cjk = 0U;
        screen->pending_missing = 0U;
    }

    while (y < screen->config.height) {
        uint16_t rows = screen->config.strip_rows;
        if (y + rows > screen->config.height) rows = (uint16_t)(screen->config.height - y);
        glyph_count_t strip_gc = {0};
        for (uint16_t r = 0U; r < rows; ++r) {
            render_row(screen, &view, (uint16_t)(y + r), screen->config.strip + (size_t)r * screen->config.width,
                       &strip_gc);
        }
        const xiaotai_live_screen_area_t area = {0U, y, screen->config.width, rows};
        const xiaotai_err_t err = screen->config.present(&area, screen->config.strip, screen->config.ctx);
        ++screen->presents;
        if (err == XIAOTAI_ERR_BUSY) {
            ++screen->failures;
            screen->dirty = true;
            screen->in_progress = true;
            screen->resume_y = y;
            screen->pending_cjk = gc.cjk;
            screen->pending_missing = gc.missing;
            wipe_bytes(&view, sizeof view);
            return XIAOTAI_ERR_BUSY;
        }
        if (err != XIAOTAI_OK) {
            ++screen->failures;
            screen->drawn = false;
            screen->dirty = true;
            screen->in_progress = false;
            screen->resume_y = 0U;
            screen->pending_cjk = 0U;
            screen->pending_missing = 0U;
            wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
            wipe_bytes(&view, sizeof view);
            return err;
        }
        gc.cjk += strip_gc.cjk;
        gc.missing += strip_gc.missing;
        y = (uint16_t)(y + rows);
        screen->resume_y = y;
    }

    screen->shown = view;
    wipe_bytes(&view, sizeof view);
    wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->in_progress = false;
    screen->resume_y = 0U;
    screen->pending_cjk = 0U;
    screen->pending_missing = 0U;
    screen->dirty = false;
    screen->drawn = true;
    ++screen->draws;
    screen->cjk_shown = (uint16_t)gc.cjk;
    screen->missing_shown = (uint16_t)gc.missing;
    screen->cjk_drawn += gc.cjk;
    screen->missing_drawn += gc.missing;
    if (painted) *painted = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw(xiaotai_live_screen_t *screen, bool *painted)
{
    if (painted) *painted = false;
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_live_screen_draw_snapshot(screen, &snap, painted);
}

static xiaotai_err_t adjust_volume(const xiaotai_ui_snapshot_t *snap, bool up, bool *acted)
{
    int next = snap->volume_percent + (up ? (int)VOLUME_STEP : -(int)VOLUME_STEP);
    if (next < 0) next = 0;
    if (next > 100) next = 100;
    if (snap->muted || next == snap->volume_percent) return XIAOTAI_OK;
    xiaotai_err_t err = post_action(XIAOTAI_UI_SET_OUTPUT, 0, (uint16_t)next, snap->muted);
    if (acted && err == XIAOTAI_OK) *acted = true;
    return err;
}

/* A press can precede the next redraw. Never redirect it to a new target or mode. */
static xiaotai_err_t check_panel_touch(const xiaotai_live_screen_t *s, uint16_t button)
{
    const xiaotai_ui_snapshot_t *shown = &s->last_snapshot;
    uint8_t intent;
    switch (button) {
    case BTN_AI_START: intent = XIAOTAI_UI_AI_START; break;
    case BTN_ROOM_JOIN: intent = XIAOTAI_UI_ROOM_JOIN; break;
    case BTN_WECHAT_AUDIO: intent = XIAOTAI_UI_WECHAT_AUDIO_DIAL; break;
    case BTN_WECHAT_VIDEO: intent = XIAOTAI_UI_WECHAT_VIDEO_DIAL; break;
    case BTN_CALL0:
    case BTN_CALL1:
    case BTN_CALL2: intent = s->shown.device_dial; break;
    case BTN_VOL_DOWN:
    case BTN_VOL_UP:
    case BTN_MUTE: intent = XIAOTAI_UI_SET_OUTPUT; break;
    case BTN_VIEW:
        intent = shown->view.state == XIAOTAI_UI_SESSION_IDLE ? XIAOTAI_UI_VIEW_OPEN : XIAOTAI_UI_VIEW_CLOSE;
        break;
    default: return XIAOTAI_OK;
    }
    xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof fresh};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&fresh);
    if (err) return err;
    if (!allowed(&fresh, intent) || fresh.provisioning != XIAOTAI_UI_SETUP_OFF ||
        binding_is_foreground(&fresh.binding) || fresh.call.ringing)
        return XIAOTAI_ERR_INVALID_STATE;
    if (intent == XIAOTAI_UI_SET_OUTPUT)
        return shown->muted == fresh.muted && shown->volume_percent == fresh.volume_percent
                   ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    if (intent == XIAOTAI_UI_VIEW_CLOSE)
        return fresh.view.state != XIAOTAI_UI_SESSION_IDLE && shown->view.generation == fresh.view.generation
                   ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    if (panel_busy(&fresh)) return XIAOTAI_ERR_INVALID_STATE;
    const bool device = button >= BTN_CALL0 && button <= BTN_CALL2;
    if ((device || button == BTN_WECHAT_AUDIO || button == BTN_WECHAT_VIDEO) &&
        shown->contacts_generation != fresh.contacts_generation)
        return XIAOTAI_ERR_INVALID_STATE;
    if (device && (s->contacts_from + (button - BTN_CALL0) >= fresh.device_count || device_dial(s, &fresh) != intent))
        return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_touch(xiaotai_live_screen_t *screen, uint16_t x, uint16_t y, bool *hit)
{
    if (hit) *hit = false;
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    if (!screen->drawn || screen->in_progress || screen->dirty) return XIAOTAI_OK;
    xiaotai_live_screen_area_t area;
    const uint16_t action = shown_action(screen, x, y, &area);
    if (action == BTN_NONE) return XIAOTAI_OK;
    const xiaotai_ui_snapshot_t *snap = &screen->last_snapshot;
    if (point_in(&s_ui_ended.area, x, y) && drop_second_press(snap)) return XIAOTAI_OK;
    const xiaotai_err_t check = check_panel_touch(screen, action);
    if (check) return check;
    if (hit) *hit = true;

    if (action >= BTN_TAB0 && action < BTN_TAB0 + XIAOTAI_LIVE_SCREEN_TABS) {
        if (snap->provisioning == XIAOTAI_UI_SETUP_OFF && !binding_is_foreground(&snap->binding)) {
            const uint8_t prev_page = screen->page;
            const uint8_t next_page = (uint8_t)(action - BTN_TAB0);
            if (screen->about) screen->dirty = true;
            screen->settings_touched = next_page == 3U;
            screen->about = false;
            screen->ota_error = XIAOTAI_OK;
            screen->page = next_page;
            if (prev_page != next_page) {
                suppress_combo_rescue_on_page_switch();
            }
            if (prev_page == 2U && next_page != 2U) {
                return release_room_mic_for_leave_fresh(screen);
            }
            if (next_page == 2U && snap->room.state == XIAOTAI_UI_SESSION_IDLE)
                return post_action(XIAOTAI_UI_ROOM_SYNC, 0, 0, 0);
        }
        return XIAOTAI_OK;
    }

    switch (action) {
    case BTN_ABOUT:
    case BTN_BACK_SETTINGS:
        screen->about = action == BTN_ABOUT;
        screen->ota_error = XIAOTAI_OK;
        screen->dirty = true;
        return XIAOTAI_OK;
    case BTN_OTA: {
        const uint64_t generation = screen->shown.ota_generation;
        const uint8_t requested = screen->shown.ota_action;
        screen->dirty = true;
        xiaotai_ui_ota_snapshot_t ota = {0};
        xiaotai_err_t err = read_ota(&ota);
        if (!err && (ota.generation != generation || ota_action(&ota) != requested || screen->ota_sent == generation))
            err = XIAOTAI_ERR_INVALID_STATE;
        if (!err) err = post_action(requested, generation, 0, 0);
        if (!err) screen->ota_sent = generation;
        screen->ota_error = err;
        screen->ota_error_generation = generation;
        return err;
    }
    case BTN_OVERLAY_YES: {
        screen->about = screen->settings_touched = false;
        const uint8_t prev_page = screen->page;
        screen->page = 1U;
        if (prev_page != 1U) {
            suppress_combo_rescue_on_page_switch();
        }
        if (prev_page == 2U) {
            (void)release_room_mic_for_leave_fresh(screen);
        }
        return post_action(XIAOTAI_UI_ANSWER, snap->call.generation, 0U, 0U);
    }
    case BTN_OVERLAY_NO:
        return end_by_user(XIAOTAI_UI_REJECT, snap->call.generation, 0U, &area);
    case BTN_WECHAT_AUDIO:
    case BTN_WECHAT_VIDEO: {
        const uint8_t dial = action == BTN_WECHAT_AUDIO ? XIAOTAI_UI_WECHAT_AUDIO_DIAL : XIAOTAI_UI_WECHAT_VIDEO_DIAL;
        const xiaotai_err_t err = post_action(dial, snap->contacts_generation, 0, 0);
        screen->dial_failed = err != XIAOTAI_OK;
        return err;
    }
    case BTN_AI_START:
        return post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
    case BTN_AI_SUBMIT:
        return post_action(XIAOTAI_UI_AI_SUBMIT, snap->ai.generation, 0U, 0U);
    case BTN_AI_STOP:
        return end_by_user(XIAOTAI_UI_AI_STOP, snap->ai.generation, 0U, &area);
    case BTN_HANGUP:
        return end_by_user(XIAOTAI_UI_HANGUP, snap->call.generation, 0U, &area);
    case BTN_ROOM_JOIN:
        return post_action(XIAOTAI_UI_ROOM_JOIN, 0U, 0U, 0U);
    case BTN_ROOM_TALK:
    case BTN_ROOM_LISTEN:
    case BTN_ROOM_LEAVE: {
        /* Never reinterpret a displayed tap after a mic change or a new room. */
        const uint64_t generation = screen->shown.room_generation;
        const uint8_t intent = action == BTN_ROOM_LEAVE ? XIAOTAI_UI_ROOM_LEAVE :
                               action == BTN_ROOM_LISTEN ? XIAOTAI_UI_ROOM_LISTEN : XIAOTAI_UI_ROOM_TALK;
        xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof fresh};
        xiaotai_err_t err = xiaotai_ui_snapshot(&fresh);
        if (err) return err;
        if (generation != fresh.room.generation || !room_touch_allowed(&fresh, intent))
            return XIAOTAI_ERR_INVALID_STATE;
        if (intent == XIAOTAI_UI_ROOM_LEAVE) {
            if (fresh.actions & (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN))
                (void)release_room_mic_for_leave(screen, &fresh);
            return post_action(intent, generation, 0U, 0U);
        }
        err = post_action(intent, generation, 0U, 0U);
        if (err == XIAOTAI_OK) {
            screen->room_mic_latched = intent == XIAOTAI_UI_ROOM_TALK;
            screen->room_mic_saw_ptt = false;
            screen->room_mic_latched_gen = screen->room_mic_latched ? generation : 0U;
        }
        return err;
    }
    case BTN_VOL_DOWN:
    case BTN_VOL_UP:
        return adjust_volume(snap, action == BTN_VOL_UP, NULL);
    case BTN_MUTE:
        return post_action(XIAOTAI_UI_SET_OUTPUT, 0U, snap->volume_percent, snap->muted ? 0U : 1U);
    case BTN_VIEW:
        if (snap->view.state != XIAOTAI_UI_SESSION_IDLE) {
            return post_action(XIAOTAI_UI_VIEW_CLOSE, snap->view.generation, 0U, 0U);
        }
        return post_action(XIAOTAI_UI_VIEW_OPEN, 0U, 0U, 0U);
    case BTN_MORE: {
        /* The displayed contacts no longer match the next dial target, even if snapshot reads stall. */
        screen->dirty = true;
        const uint16_t next = (uint16_t)(screen->contacts_from + CONTACTS_SHOWN);
        if (next < snap->device_count) {
            screen->contacts_from = next;
        } else {
            screen->contacts_from = 0U;
            screen->video_mode = !screen->video_mode;
        }
        return XIAOTAI_OK;
    }
    case BTN_BIND_CONFIRM:
        return post_action(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U);
    case BTN_BIND_CANCEL:
        return post_action(XIAOTAI_UI_BIND_CANCEL, snap->binding.generation, 0U, 0U);
    case BTN_BIND_RETRY:
        return post_action(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U);
    default:
        if (action >= BTN_CALL0 && action <= BTN_CALL2) {
            const uint16_t idx = (uint16_t)(screen->contacts_from + (action - BTN_CALL0));
            return post_action(screen->shown.device_dial, snap->contacts_generation, idx, 0U);
        }
        return XIAOTAI_ERR_NOT_FOUND;
    }
}

xiaotai_err_t xiaotai_live_screen_key(xiaotai_live_screen_t *screen)
{
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (snap.call.ringing != 0U) {
        return post_action(call_answerable(&snap.call) ? XIAOTAI_UI_ANSWER : XIAOTAI_UI_HANGUP, snap.call.generation,
                           0U, 0U);
    }
    if (snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
        return post_action(XIAOTAI_UI_AI_SUBMIT, snap.ai.generation, 0U, 0U);
    }
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) {
        return post_action(XIAOTAI_UI_AI_STOP, snap.ai.generation, 0U, 0U);
    }
    return post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
}

void xiaotai_live_screen_invalidate(xiaotai_live_screen_t *screen)
{
    if (!screen) return;
    wipe_bytes(&screen->shown, sizeof screen->shown);
    wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->drawn = false;
    screen->held_dial = BTN_NONE;
    screen->dirty = true;
    screen->in_progress = false;
    screen->resume_y = 0U;
    screen->pending_cjk = 0U;
    screen->pending_missing = 0U;
    screen->video_active = false;
    screen->video_last_seq = 0U;
    screen->video_last_rotation = 0U;
}

void xiaotai_live_screen_set_page(xiaotai_live_screen_t *screen, uint8_t page)
{
    if (!screen || page >= XIAOTAI_LIVE_SCREEN_TABS) return;
    const uint8_t prev_page = screen->page;
    if (screen->about || screen->settings_touched) screen->dirty = true;
    screen->about = screen->settings_touched = false;
    screen->page = page;
    if (prev_page != page) {
        suppress_combo_rescue_on_page_switch();
    }
    if (prev_page == 2U && page != 2U) {
        (void)release_room_mic_for_leave_fresh(screen);
    }
}

const xiaotai_live_screen_view_t *xiaotai_live_screen_view(const xiaotai_live_screen_t *screen)
{
    return screen ? &screen->shown : NULL;
}

/* ------------------------------------------- live_assembly.h L1 wiring */

enum {
    LIVE_UI_INSTALL_EMPTY = 0U,
    LIVE_UI_INSTALL_BUSY = 1U,
    LIVE_UI_INSTALL_DONE = 2U
};

#define LIVE_UI_STEP_PERIOD_MS 20U
#define LIVE_UI_KEY_CAPS_KEYS                                                                              \
    (XIAOTAI_LIVE_KEY_CAP_MAIN | XIAOTAI_LIVE_KEY_CAP_VOL_UP | XIAOTAI_LIVE_KEY_CAP_VOL_DOWN |             \
     XIAOTAI_LIVE_KEY_CAP_PTT | XIAOTAI_LIVE_KEY_CAP_CALL | XIAOTAI_LIVE_KEY_CAP_AUX1 |                    \
     XIAOTAI_LIVE_KEY_CAP_AUX2)
#define LIVE_UI_KEY_CAPS_ALL (XIAOTAI_LIVE_KEY_CAPS_EXPLICIT | LIVE_UI_KEY_CAPS_KEYS)

static atomic_uint s_ui_install_state;
static xiaotai_live_display_t s_ui_display;
static atomic_uint s_ui_video_state;
static xiaotai_live_video_source_t s_ui_video_source;
static bool s_ui_touch_down;
static uint64_t s_ui_last_room_gen;
static uint64_t s_ui_room_hold_gen;
static uint64_t s_ui_room_press_gen;
static bool s_ui_app_foreground = true;
static bool s_ui_pending_release;
static uint64_t s_ui_pending_release_gen;
static xiaotai_key_gesture_state_t s_ui_gesture;
static uint64_t s_ui_answered_gen; /* undeclared keys only: the call a press answered, and the latest press on it */
static uint32_t s_ui_answered_ms;
static xiaotai_live_screen_t s_ui_app_screen;
static uint16_t *s_ui_app_strip;
static bool s_ui_app_bound;
static uint32_t s_ui_app_timer;
static uint32_t s_ui_poll_err_count;
static xiaotai_err_t s_ui_poll_last_err;
static uint32_t s_ui_draw_err_count;
static xiaotai_err_t s_ui_draw_last_err;
static uint32_t s_ui_step_err_count;
static xiaotai_err_t s_ui_step_last_err;

#define LIVE_UI_LOG_REPEAT_STRIDE 256U

static bool should_log_repeated_error(uint32_t count, xiaotai_err_t err, xiaotai_err_t prev_err)
{
    return count == 1U || err != prev_err || (count % LIVE_UI_LOG_REPEAT_STRIDE) == 0U;
}

static void suppress_combo_rescue_on_page_switch(void)
{
    xiaotai_key_gesture_suppress_combo_rescue(&s_ui_gesture);
}

static void clear_pending_release(void)
{
    s_ui_pending_release = false;
    s_ui_pending_release_gen = 0U;
}

static xiaotai_err_t post_room_listen_with_retry(uint64_t room_gen, bool *acted)
{
    if (room_gen == 0U) return XIAOTAI_OK;
    const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_LISTEN, room_gen, 0U, 0U);
    if (perr == XIAOTAI_OK) {
        clear_pending_release();
        if (acted) *acted = true;
    } else if (perr == XIAOTAI_ERR_BUSY) {
        s_ui_pending_release = true;
        s_ui_pending_release_gen = room_gen;
    } else {
        clear_pending_release();
    }
    return perr;
}

static xiaotai_err_t release_room_mic_for_leave(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap)
{
    uint64_t room_gen = 0U;
    if (snap && snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) {
        const bool latched = screen && screen->room_mic_latched && screen->room_mic_latched_gen == snap->room.generation;
        const bool key_held = s_ui_room_hold_gen != 0U && s_ui_room_hold_gen == snap->room.generation;
        const bool pending_same =
            s_ui_pending_release &&
            (s_ui_pending_release_gen == 0U || s_ui_pending_release_gen == snap->room.generation);
        if (snap->ptt != 0U || latched || key_held || pending_same) {
            room_gen = snap->room.generation;
        } else if (s_ui_pending_release && s_ui_pending_release_gen != snap->room.generation) {
            clear_pending_release();
        }
    } else if (snap && snap->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        clear_pending_release();
    }
    if (screen) {
        screen->room_mic_latched = false;
        screen->room_mic_saw_ptt = false;
        screen->room_mic_latched_gen = 0U;
    }
    if (room_gen == 0U) return XIAOTAI_OK;
    return post_room_listen_with_retry(room_gen, NULL);
}

static xiaotai_err_t release_room_mic_for_leave_fresh(xiaotai_live_screen_t *screen)
{
    xiaotai_ui_snapshot_t fresh = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof fresh};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&fresh);
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY && !s_ui_pending_release) {
            uint64_t known_gen = s_ui_room_hold_gen;
            if (known_gen == 0U && screen && screen->room_mic_latched && screen->room_mic_latched_gen != 0U) {
                known_gen = screen->room_mic_latched_gen;
            }
            if (known_gen == 0U && screen && screen->drawn &&
                screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                (screen->last_snapshot.ptt != 0U || screen->room_mic_latched)) {
                known_gen = screen->last_snapshot.room.generation;
            }
            if (known_gen == 0U && s_ui_last_room_gen != 0U &&
                (screen == NULL || screen->last_snapshot.ptt != 0U)) {
                known_gen = s_ui_last_room_gen;
            }
            /* Even when known_gen == 0U (e.g., stale IDLE last_snapshot before
             * backend opened room+PTT), arm pending release with gen=0U so the
             * next fresh snapshot releases an active PTT or clears cleanly. */
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
        if (screen) {
            screen->room_mic_latched = false;
            screen->room_mic_saw_ptt = false;
            screen->room_mic_latched_gen = 0U;
        }
        return err;
    }
    s_ui_last_room_gen = (fresh.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? fresh.room.generation : 0U;
    return release_room_mic_for_leave(screen, &fresh);
}

static xiaotai_err_t service_pending_room_release(const xiaotai_ui_snapshot_t *snap, bool *acted)
{
    if (!s_ui_pending_release) return XIAOTAI_OK;
    if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen != 0U && snap->room.generation != s_ui_pending_release_gen) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    if (s_ui_pending_release_gen == 0U && snap->ptt == 0U) {
        clear_pending_release();
        return XIAOTAI_OK;
    }
    return post_room_listen_with_retry(snap->room.generation, acted);
}

static void release_mic_on_background(xiaotai_live_screen_t *screen)
{
    const uint64_t held_gen = s_ui_room_hold_gen;
    xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_BUSY && !s_ui_pending_release) {
            uint64_t known_gen = held_gen;
            if (known_gen == 0U && screen && screen->room_mic_latched && screen->room_mic_latched_gen != 0U) {
                known_gen = screen->room_mic_latched_gen;
            }
            if (known_gen == 0U && screen && screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE &&
                (screen->last_snapshot.ptt != 0U || screen->room_mic_latched)) {
                known_gen = screen->last_snapshot.room.generation;
            }
            if (known_gen == 0U && s_ui_last_room_gen != 0U &&
                (screen == NULL || screen->last_snapshot.ptt != 0U)) {
                known_gen = s_ui_last_room_gen;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
        s_ui_room_hold_gen = 0U;
        if (screen) {
            screen->room_mic_latched = false;
            screen->room_mic_saw_ptt = false;
            screen->room_mic_latched_gen = 0U;
        }
        return;
    }
    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;
    (void)release_room_mic_for_leave(screen, &snap);
    s_ui_room_hold_gen = 0U;
}

static void release_ui_app_resources(void)
{
    if (s_ui_app_timer != 0U) {
        if (xiaotai_framework_active()) xiaotai_timer_cancel(s_ui_app_timer);
        s_ui_app_timer = 0U;
    }
    s_ui_app_bound = false;
    wipe_bytes(&s_ui_app_screen, sizeof s_ui_app_screen);
    if (s_ui_app_strip) {
        xiaotai_mem_free(s_ui_app_strip);
        s_ui_app_strip = NULL;
    }
}

static void reset_ui_input_state(void)
{
    s_ui_touch_down = false;
    s_ui_last_room_gen = 0U;
    s_ui_room_hold_gen = 0U;
    s_ui_room_press_gen = 0U;
    s_ui_answered_gen = 0U;
    memset(&s_ui_ended, 0, sizeof s_ui_ended);
    s_ui_app_foreground = true;
    s_ui_poll_err_count = 0U;
    s_ui_poll_last_err = XIAOTAI_OK;
    s_ui_draw_err_count = 0U;
    s_ui_draw_last_err = XIAOTAI_OK;
    s_ui_step_err_count = 0U;
    s_ui_step_last_err = XIAOTAI_OK;
    xiaotai_key_gesture_init(&s_ui_gesture, s_ui_display.declared_keys);
    clear_pending_release();
    release_ui_app_resources();
}

static xiaotai_err_t installed_present_adapter(const xiaotai_live_screen_area_t *area, const uint16_t *pixels,
                                               void *ctx)
{
    (void)ctx;
    if (!area || !pixels) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE ||
        !s_ui_display.present) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    return s_ui_display.present(area->x, area->y, area->width, area->height, pixels);
}

static uint32_t monotonic_now_ms(void)
{
    const int64_t us = xiaotai_time_us();
    return us > 0 ? (uint32_t)((uint64_t)us / 1000U) : 0U;
}

static bool ended_page_shown(const xiaotai_live_screen_t *screen)
{
    if (!screen || !screen->drawn) return false;
    const xiaotai_live_screen_view_t *v = &screen->shown;
    return s_ui_ended.ai ? v->buttons[1].action == BTN_AI_STOP : v->overlay || v->buttons[0].action == BTN_HANGUP;
}

/* Runs on every input poll. The window counts from the poll that finds the old page gone, not from the request: the
 * platform and the panel may be slow. A panel that stays busy does not hold the key back for longer than the wait. */
static void watch_ended(const xiaotai_live_screen_t *screen)
{
    if (s_ui_ended.generation == 0U) return;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    if (xiaotai_ui_snapshot(&snap) != XIAOTAI_OK) return;
    const uint32_t now_ms = monotonic_now_ms();
    const bool live = s_ui_ended.ai ? snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                          snap.ai.generation == s_ui_ended.generation
                                    : snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                                          snap.call.generation == s_ui_ended.generation;
    if (live) s_ui_ended.over_ms = now_ms;
    if (live || (ended_page_shown(screen) && (uint32_t)(now_ms - s_ui_ended.over_ms) < ENDED_PAGE_WAIT_MS)) {
        s_ui_ended.gone = false;
    } else if (!s_ui_ended.gone) {
        s_ui_ended.gone = true;
        s_ui_ended.gone_ms = now_ms;
    } else if ((uint32_t)(now_ms - s_ui_ended.gone_ms) >= XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_ended.generation = 0U;
    }
}

/* Undeclared keys act on the press itself. The rest of a double click must not hang up the call it just answered. */
static xiaotai_err_t press_incoming_call(const xiaotai_ui_call_t *call, bool *acted)
{
    const uint32_t now_ms = monotonic_now_ms();
    const bool answer = call_answerable(call);
    if (!answer && s_ui_answered_gen == call->generation &&
        (uint32_t)(now_ms - s_ui_answered_ms) < XIAOTAI_KEY_DOUBLE_WINDOW_MS) {
        s_ui_answered_ms = now_ms;
        return XIAOTAI_OK;
    }
    if (acted) *acted = true;
    const xiaotai_err_t err = answer ? post_action(XIAOTAI_UI_ANSWER, call->generation, 0U, 0U)
                                     : end_by_user(XIAOTAI_UI_HANGUP, call->generation, XIAOTAI_LIVE_KEY_PRESSED, NULL);
    if (answer && err == XIAOTAI_OK) {
        s_ui_answered_gen = call->generation;
        s_ui_answered_ms = now_ms;
    }
    return err;
}

static xiaotai_err_t dispatch_main_key(const xiaotai_live_screen_t *screen, uint32_t keys, bool *acted)
{
    const bool pressed = (keys & XIAOTAI_LIVE_KEY_PRESSED) != 0U;
    const bool released = (keys & XIAOTAI_LIVE_KEY_RELEASED) != 0U;

    /* A fresh press immediately supersedes any stale pending release intent. */
    if (pressed && !released) {
        clear_pending_release();
    }
    if (!pressed && !released && !s_ui_pending_release) return XIAOTAI_OK;

    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (released && err == XIAOTAI_ERR_BUSY) {
            /* Never discard KEY_RELEASED when snapshot read contends: retain
             * pending release locked to the last observed active room gen. */
            uint64_t known_gen = s_ui_last_room_gen;
            if (known_gen == 0U && screen != NULL && screen->drawn &&
                screen->last_snapshot.room.state == XIAOTAI_UI_SESSION_ACTIVE) {
                known_gen = screen->last_snapshot.room.generation;
            }
            s_ui_pending_release = true;
            s_ui_pending_release_gen = known_gen;
        }
        return err;
    }

    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    if (released || (!pressed && s_ui_pending_release)) {
        const bool is_retry = !released && s_ui_pending_release;
        if (snap.room.state != XIAOTAI_UI_SESSION_ACTIVE) {
            clear_pending_release();
            return XIAOTAI_OK;
        }
        if (is_retry && s_ui_pending_release_gen != 0U && snap.room.generation != s_ui_pending_release_gen) {
            /* Room changed generation: clear pending release, never affect new room. */
            clear_pending_release();
            return XIAOTAI_OK;
        }
        /* Never clear pending_release solely from transient snap.ptt == 0:
         * an earlier LISTEN1 + queued TALK2 in FIFO can momentarily show ptt==0
         * before TALK2 dequeues. Deliver one ROOM_LISTEN into FIFO to close. */
        const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_LISTEN, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK) {
            clear_pending_release();
            if (acted) *acted = true;
        } else if (perr == XIAOTAI_ERR_BUSY) {
            s_ui_pending_release = true;
            s_ui_pending_release_gen = snap.room.generation;
        } else {
            clear_pending_release();
        }
        return perr;
    }

    if (pressed && drop_second_key(&snap, XIAOTAI_LIVE_KEY_PRESSED) == 0U) return XIAOTAI_OK;
    if (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE && pressed) {
        const xiaotai_err_t perr = post_action(XIAOTAI_UI_ROOM_TALK, snap.room.generation, 0U, 0U);
        if (perr == XIAOTAI_OK && acted) *acted = true;
        return perr;
    }
    if (!pressed) return XIAOTAI_OK;

    if (snap.binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) {
        if (acted) *acted = true;
        return post_action(XIAOTAI_UI_BIND_CONFIRM, snap.binding.generation, 0U, 0U);
    }
    if (snap.call.ringing != 0U) return press_incoming_call(&snap.call, acted);
    if (screen && screen->config.dual_eyes && snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        if (acted) *acted = true;
        return end_by_user(XIAOTAI_UI_HANGUP, snap.call.generation, XIAOTAI_LIVE_KEY_PRESSED, NULL);
    }
    if (!snap.resident) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (acted) *acted = true;
    if (snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE) {
        return post_action(XIAOTAI_UI_AI_SUBMIT, snap.ai.generation, 0U, 0U);
    }
    if (snap.ai.state != XIAOTAI_UI_SESSION_IDLE) {
        return end_by_user(XIAOTAI_UI_AI_STOP, snap.ai.generation, XIAOTAI_LIVE_KEY_PRESSED, NULL);
    }
    return post_action(XIAOTAI_UI_AI_START, 0U, 0U, 0U);
}

/* The binding page holds nothing a key could interrupt, except while saving.
 * A board with keys only has no other way out of it than retry, a new network or a reset. */
static bool binding_takes_keys(const xiaotai_ui_snapshot_t *snap)
{
    return snap->provisioning == XIAOTAI_UI_SETUP_OFF &&
           (snap->binding.state == XIAOTAI_UI_BIND_WAITING || snap->binding.state == XIAOTAI_UI_BIND_FAILED ||
            snap->binding.state == XIAOTAI_UI_BIND_SAVE_FAILED || binding_cancelled(&snap->binding));
}

static xiaotai_key_ctx_t snapshot_key_ctx(const xiaotai_ui_snapshot_t *snap)
{
    if (snap->provisioning != XIAOTAI_UI_SETUP_OFF) return XIAOTAI_KEY_CTX_PROVISIONING;
    if (binding_takes_keys(snap)) return XIAOTAI_KEY_CTX_IDLE; /* the standby holds; see dispatch for clicks */
    if (snap->binding.state == XIAOTAI_UI_BIND_PENDING_CONFIRM) return XIAOTAI_KEY_CTX_BIND_CONFIRM;
    if (binding_is_foreground(&snap->binding)) return XIAOTAI_KEY_CTX_PROVISIONING;
    if (call_answerable(&snap->call)) return XIAOTAI_KEY_CTX_RINGING;
    if (snap->call.state != XIAOTAI_UI_CALL_IDLE) return XIAOTAI_KEY_CTX_IN_CALL;
    if (snap->room.state == XIAOTAI_UI_SESSION_ACTIVE) return XIAOTAI_KEY_CTX_ROOM_ACTIVE;
    if (snap->room.state == XIAOTAI_UI_SESSION_CONNECTING) return XIAOTAI_KEY_CTX_ROOM_CONNECTING;
    if (snap->ai.state != XIAOTAI_UI_SESSION_IDLE) return XIAOTAI_KEY_CTX_AI;
    return XIAOTAI_KEY_CTX_IDLE;
}

static xiaotai_err_t post_with_acted(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted, bool *acted)
{
    const xiaotai_err_t err = post_action(action, generation, value, muted);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}

static xiaotai_err_t end_by_key(uint8_t action, uint64_t generation, xiaotai_key_id_t key, bool *acted)
{
    const uint32_t edge = key == XIAOTAI_KEY_ID_CALL ? XIAOTAI_LIVE_KEY_CALL_PRESSED : XIAOTAI_LIVE_KEY_PRESSED;
    const xiaotai_err_t err = end_by_user(action, generation, edge, NULL);
    if (err == XIAOTAI_OK && acted) *acted = true;
    return err;
}

static xiaotai_err_t dispatch_gesture_event(const xiaotai_ui_snapshot_t *snap, xiaotai_key_ctx_t ctx,
                                            const xiaotai_key_gesture_event_t *ev, bool *acted)
{
    switch (ev->kind) {
    case XIAOTAI_KEY_GESTURE_HOLD_START: {
        if (!s_ui_app_foreground || snap->room.state != XIAOTAI_UI_SESSION_ACTIVE ||
            (s_ui_room_press_gen != 0U && s_ui_room_press_gen != snap->room.generation)) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            return XIAOTAI_OK;
        }
        clear_pending_release();
        const xiaotai_err_t perr = post_with_acted(XIAOTAI_UI_ROOM_TALK, snap->room.generation, 0U, 0U, acted);
        s_ui_room_hold_gen = (perr == XIAOTAI_OK) ? snap->room.generation : 0U;
        return perr;
    }
    case XIAOTAI_KEY_GESTURE_HOLD_END: {
        const uint64_t hold_gen = s_ui_room_hold_gen;
        s_ui_room_hold_gen = 0U;
        if (snap->room.state != XIAOTAI_UI_SESSION_ACTIVE || hold_gen == 0U || snap->room.generation != hold_gen) {
            if (s_ui_pending_release &&
                (s_ui_pending_release_gen == 0U || s_ui_pending_release_gen == hold_gen)) {
                clear_pending_release();
            }
            return XIAOTAI_OK;
        }
        return post_room_listen_with_retry(hold_gen, acted);
    }
    case XIAOTAI_KEY_GESTURE_REPROVISION:
        return post_with_acted(XIAOTAI_UI_REPROVISION, 0U, 0U, 0U, acted);
    case XIAOTAI_KEY_GESTURE_FACTORY_RESET:
        return post_with_acted(XIAOTAI_UI_FACTORY_RESET, 0U, 0U, 0U, acted);
    default:
        break;
    }

    if (ev->key == XIAOTAI_KEY_ID_VOL_UP || ev->key == XIAOTAI_KEY_ID_VOL_DOWN) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
            return adjust_volume(snap, ev->key == XIAOTAI_KEY_ID_VOL_UP, acted);
        }
        return XIAOTAI_OK;
    }

    if (binding_takes_keys(snap)) {
        if (ev->key == XIAOTAI_KEY_ID_MAIN && ev->kind == XIAOTAI_KEY_GESTURE_SHORT &&
            snap->binding.state != XIAOTAI_UI_BIND_WAITING &&
            (!binding_cancelled(&snap->binding) || (snap->actions & (UINT64_C(1) << XIAOTAI_UI_BIND_RETRY)))) {
            return post_with_acted(XIAOTAI_UI_BIND_RETRY, snap->binding.generation, 0U, 0U, acted);
        }
        return XIAOTAI_OK;
    }

    if (ev->key == XIAOTAI_KEY_ID_PTT) {
        if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT && ctx == XIAOTAI_KEY_CTX_IDLE) {
            return post_with_acted(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0U, 0U, 0U, acted);
        }
        return XIAOTAI_OK;
    }

    if (ev->key == XIAOTAI_KEY_ID_CALL) {
        if (ctx == XIAOTAI_KEY_CTX_RINGING) {
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                return post_with_acted(XIAOTAI_UI_ANSWER, snap->call.generation, 0U, 0U, acted);
            }
            if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE || ev->kind == XIAOTAI_KEY_GESTURE_LONG_700) {
                return end_by_key(XIAOTAI_UI_REJECT, snap->call.generation, ev->key, acted);
            }
        } else if (ctx == XIAOTAI_KEY_CTX_IN_CALL) {
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                return end_by_key(XIAOTAI_UI_HANGUP, snap->call.generation, ev->key, acted);
            }
        } else if (ctx == XIAOTAI_KEY_CTX_IDLE && ev->kind == XIAOTAI_KEY_GESTURE_SHORT &&
                   snap->contacts_generation != 0U) {
            return post_with_acted(XIAOTAI_UI_WECHAT_AUDIO_DIAL, snap->contacts_generation, 0U, 0U, acted);
        }
        return XIAOTAI_OK;
    }

    if (ev->key == XIAOTAI_KEY_ID_MAIN) {
        switch (ctx) {
        case XIAOTAI_KEY_CTX_BIND_CONFIRM:
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                return post_with_acted(XIAOTAI_UI_BIND_CONFIRM, snap->binding.generation, 0U, 0U, acted);
            }
            break;
        case XIAOTAI_KEY_CTX_RINGING:
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                return post_with_acted(XIAOTAI_UI_ANSWER, snap->call.generation, 0U, 0U, acted);
            }
            if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE || ev->kind == XIAOTAI_KEY_GESTURE_LONG_700) {
                return end_by_key(XIAOTAI_UI_REJECT, snap->call.generation, ev->key, acted);
            }
            break;
        case XIAOTAI_KEY_CTX_IN_CALL:
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                return end_by_key(XIAOTAI_UI_HANGUP, snap->call.generation, ev->key, acted);
            }
            break;
        case XIAOTAI_KEY_CTX_ROOM_ACTIVE:
        case XIAOTAI_KEY_CTX_ROOM_CONNECTING:
            if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE) {
                return post_with_acted(XIAOTAI_UI_ROOM_LEAVE, snap->room.generation, 0U, 0U, acted);
            }
            break;
        case XIAOTAI_KEY_CTX_AI:
            if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE || ev->kind == XIAOTAI_KEY_GESTURE_LONG_700) {
                return end_by_key(XIAOTAI_UI_AI_STOP, snap->ai.generation, ev->key, acted);
            }
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                if (snap->ai.state != XIAOTAI_UI_SESSION_ACTIVE) {
                    return end_by_key(XIAOTAI_UI_AI_STOP, snap->ai.generation, ev->key, acted);
                }
                return post_with_acted(XIAOTAI_UI_AI_SUBMIT, snap->ai.generation, 0U, 0U, acted);
            }
            break;
        case XIAOTAI_KEY_CTX_IDLE:
            if (ev->kind == XIAOTAI_KEY_GESTURE_DOUBLE) {
                return post_with_acted(XIAOTAI_UI_ROOM_JOIN_ASSIGNED, 0U, 0U, 0U, acted);
            }
            if (ev->kind == XIAOTAI_KEY_GESTURE_SHORT) {
                if (!snap->resident) return XIAOTAI_ERR_NOT_SUPPORTED;
                return post_with_acted(XIAOTAI_UI_AI_START, 0U, 0U, 0U, acted);
            }
            break;
        default:
            break;
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t dispatch_explicit_keys(const xiaotai_live_screen_t *screen, uint32_t declared_keys,
                                            uint32_t raw_keys, bool *acted)
{
    (void)screen;
    const uint32_t filtered = xiaotai_key_gesture_filter_keys(declared_keys, raw_keys);
    if (filtered == 0U && xiaotai_key_gesture_idle(&s_ui_gesture) && !s_ui_pending_release) {
        return XIAOTAI_OK;
    }

    const uint32_t now_ms = monotonic_now_ms();
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = xiaotai_ui_snapshot(&snap);
    if (err != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (err == XIAOTAI_ERR_BUSY && hold_gen != 0U) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
        }
        return err;
    }

    s_ui_last_room_gen = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE) ? snap.room.generation : 0U;

    /* Never let a room hold or <250ms residual press carried across a room
     * generation change or background state fire ROOM_TALK or release the new room's mic. */
    const bool room_active = (snap.room.state == XIAOTAI_UI_SESSION_ACTIVE);
    if (!s_ui_app_foreground || !room_active) {
        if (s_ui_room_hold_gen != 0U || s_ui_room_press_gen != 0U) {
            xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
            s_ui_room_hold_gen = 0U;
            s_ui_room_press_gen = 0U;
        }
    } else if ((s_ui_room_hold_gen != 0U && snap.room.generation != s_ui_room_hold_gen) ||
               (s_ui_room_press_gen != 0U && snap.room.generation != s_ui_room_press_gen)) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_hold_gen = 0U;
        s_ui_room_press_gen = 0U;
    }

    /* Always service a pending room release before spending another queue slot. */
    const xiaotai_err_t rerr = service_pending_room_release(&snap, acted);
    if (rerr != XIAOTAI_OK) {
        if (xiaotai_key_gesture_consume_busy(&s_ui_gesture, filtered, now_ms)) {
            const uint64_t hold_gen = s_ui_room_hold_gen;
            s_ui_room_hold_gen = 0U;
            if (rerr == XIAOTAI_ERR_BUSY && hold_gen != 0U && !s_ui_pending_release) {
                s_ui_pending_release = true;
                s_ui_pending_release_gen = hold_gen;
            }
        }
        return rerr;
    }

    const bool room_key_pressed =
        (filtered & (XIAOTAI_LIVE_KEY_PRESSED | XIAOTAI_LIVE_KEY_PTT_PRESSED)) != 0U;
    if (room_active && room_key_pressed && s_ui_app_foreground &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = snap.room.generation;
    }

    const xiaotai_key_ctx_t ctx = snapshot_key_ctx(&snap);
    xiaotai_key_gesture_event_t events[XIAOTAI_KEY_EVENTS_MAX];
    const size_t n = xiaotai_key_gesture_step(&s_ui_gesture, drop_second_key(&snap, filtered), now_ms, ctx, events,
                                              XIAOTAI_KEY_EVENTS_MAX);
    if (!s_ui_gesture.slots[XIAOTAI_KEY_ID_MAIN].down &&
        !s_ui_gesture.slots[XIAOTAI_KEY_ID_PTT].down) {
        s_ui_room_press_gen = 0U;
    } else if (!s_ui_app_foreground && room_active) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_press_gen = 0U;
    }
    xiaotai_err_t first_err = XIAOTAI_OK;
    for (size_t i = 0U; i < n; ++i) {
        const xiaotai_err_t derr = dispatch_gesture_event(&snap, ctx, &events[i], acted);
        if (first_err == XIAOTAI_OK && derr != XIAOTAI_OK) first_err = derr;
    }
    return first_err;
}

static xiaotai_err_t dispatch_key_edges(const xiaotai_live_screen_t *screen, uint32_t keys, bool *acted)
{
    if ((s_ui_display.declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) != 0U) {
        return dispatch_explicit_keys(screen, s_ui_display.declared_keys, keys, acted);
    }
    /* Legacy zero-initialized callers (declared_keys == 0U): preserve existing
     * main / vol_up / vol_down immediate edge behavior for zero regression. */
    /* Always service a pending room release before spending another queue slot. */
    xiaotai_err_t err = dispatch_main_key(screen, keys, acted);
    const bool up = (keys & XIAOTAI_LIVE_KEY_VOL_UP_PRESSED) != 0;
    const bool down = (keys & XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED) != 0;
    if (err != XIAOTAI_OK || up == down) return err;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    err = xiaotai_ui_snapshot(&snap);
    return err == XIAOTAI_OK ? adjust_volume(&snap, up, acted) : err;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    if (!display) return XIAOTAI_ERR_INVALID_ARG;
    if ((display->declared_keys & ~LIVE_UI_KEY_CAPS_ALL) != 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (display->declared_keys != 0U && (display->declared_keys & XIAOTAI_LIVE_KEY_CAPS_EXPLICIT) == 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->poll == NULL && (display->declared_keys & LIVE_UI_KEY_CAPS_KEYS) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (display->present != NULL) {
        if (display->width == 0U || display->height == 0U || display->strip_rows == 0U ||
            display->strip_rows > display->height) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    } else {
        /* Headless (with or without poll) MUST have all display geometry fields zeroed. */
        if (display->width != 0U || display->height != 0U || display->strip_rows != 0U || display->swap_bytes) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned expected = LIVE_UI_INSTALL_EMPTY;
    if (!atomic_compare_exchange_strong_explicit(&s_ui_install_state, &expected, LIVE_UI_INSTALL_BUSY,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        return XIAOTAI_ERR_INVALID_STATE;
    }

    s_ui_display = *display;
    reset_ui_input_state();
    if (xiaotai_framework_active()) {
        wipe_bytes(&s_ui_display, sizeof s_ui_display);
        atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void)
{
    (void)atomic_exchange_explicit(&s_ui_install_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    wipe_bytes(&s_ui_display, sizeof s_ui_display);
    (void)atomic_exchange_explicit(&s_ui_video_state, LIVE_UI_INSTALL_BUSY, memory_order_acq_rel);
    wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
    atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    reset_ui_input_state();
    atomic_store_explicit(&s_ui_install_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
}

bool xiaotai_live_ui_installed(xiaotai_live_display_t *out)
{
    if (atomic_load_explicit(&s_ui_install_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_display;
    return true;
}

xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    const bool clear = (source == NULL) || (source->acquire == NULL && source->release == NULL);
    if (!clear && (source->acquire == NULL || source->release == NULL)) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    unsigned prev = atomic_load_explicit(&s_ui_video_state, memory_order_acquire);
    for (;;) {
        if (prev == LIVE_UI_INSTALL_BUSY) return XIAOTAI_ERR_INVALID_STATE;
        if (atomic_compare_exchange_weak_explicit(&s_ui_video_state, &prev, LIVE_UI_INSTALL_BUSY,
                                                  memory_order_acq_rel, memory_order_acquire)) {
            break;
        }
    }

    if (xiaotai_framework_active()) {
        atomic_store_explicit(&s_ui_video_state, prev, memory_order_release);
        return XIAOTAI_ERR_INVALID_STATE;
    }

    if (clear) {
        wipe_bytes(&s_ui_video_source, sizeof s_ui_video_source);
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_EMPTY, memory_order_release);
    } else {
        s_ui_video_source = *source;
        atomic_store_explicit(&s_ui_video_state, LIVE_UI_INSTALL_DONE, memory_order_release);
    }
    return XIAOTAI_OK;
}

bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out)
{
    if (atomic_load_explicit(&s_ui_video_state, memory_order_acquire) != LIVE_UI_INSTALL_DONE) {
        return false;
    }
    if (out) *out = s_ui_video_source;
    return true;
}

xiaotai_err_t xiaotai_live_ui_bind_screen(xiaotai_live_screen_t *screen, uint16_t *strip)
{
    if (!screen || !strip) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.present) return XIAOTAI_ERR_NOT_SUPPORTED;

    const xiaotai_live_screen_config_t cfg = {
#if defined(XIAOTAI_DUAL_EYES) && XIAOTAI_DUAL_EYES
        .dual_eyes = true,
#endif
        .width = disp.width,
        .height = disp.height,
        .strip = strip,
        .strip_rows = disp.strip_rows,
        .swap_bytes = disp.swap_bytes,
        .present = installed_present_adapter,
        .ctx = NULL,
    };
    return xiaotai_live_screen_init(screen, &cfg);
}

xiaotai_err_t xiaotai_live_ui_poll_input(xiaotai_live_screen_t *screen, xiaotai_live_input_t *out_sample, bool *acted)
{
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;
    if (!disp.poll) return XIAOTAI_OK;
    watch_ended(screen);

    xiaotai_live_input_t sample = {0};
    const xiaotai_err_t err = disp.poll(&sample);
    if (err != XIAOTAI_OK) {
        /* A panel that keeps failing must not stop the keys: without a new edge this retries a release that found
         * the UI busy and lets held keys and clicks reach their time. The caller still gets the poll error. */
        (void)dispatch_key_edges(screen, 0U, acted);
        return err;
    }
    if (out_sample) *out_sample = sample;

    bool key_acted = false;
    const xiaotai_err_t kerr = dispatch_key_edges(screen, sample.keys, &key_acted);
    if (key_acted && acted) *acted = true;

    bool landing = sample.down && !s_ui_touch_down;
    /* While painting, only remember a held home dial. Never translate it
     * into another action when a different page or overlay becomes visible. */
    if (screen && screen->drawn) {
        xiaotai_live_screen_area_t area;
        const uint16_t action = shown_action(screen, sample.x, sample.y, &area);
        if (!sample.down || action != screen->held_dial) screen->held_dial = BTN_NONE;
        if (landing && screen->in_progress && (action == BTN_WECHAT_VIDEO || action == BTN_WECHAT_AUDIO) &&
            !screen->pending_view.overlay && !memcmp(screen->shown.buttons, screen->pending_view.buttons,
                                                     sizeof screen->shown.buttons))
            screen->held_dial = action;
        if (screen->held_dial && !screen->in_progress && !screen->dirty) {
            landing = true;
            screen->held_dial = BTN_NONE;
        }
    }
    s_ui_touch_down = sample.down;
    if (kerr != XIAOTAI_OK) return kerr;

    if (landing && disp.present != NULL && screen != NULL && screen->drawn && !screen->in_progress && !screen->dirty) {
        bool hit = false;
        const xiaotai_err_t terr = xiaotai_live_screen_touch(screen, sample.x, sample.y, &hit);
        if (hit && acted) *acted = true;
        return terr;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_step(xiaotai_live_screen_t *screen, bool *painted, bool *acted)
{
    if (painted) *painted = false;
    if (acted) *acted = false;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_err_t perr = XIAOTAI_OK;
    if (disp.poll != NULL) {
        perr = xiaotai_live_ui_poll_input(screen, NULL, acted);
        if (perr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_poll_last_err;
            ++s_ui_poll_err_count;
            s_ui_poll_last_err = perr;
            if (should_log_repeated_error(s_ui_poll_err_count, perr, prev)) {
                XIAOTAI_LOGW(LIVE_UI_TAG, "input poll failed: err=%d count=%" PRIu32, (int)perr, s_ui_poll_err_count);
            }
        } else if (s_ui_poll_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "input poll recovered after %" PRIu32 " errors", s_ui_poll_err_count);
            s_ui_poll_err_count = 0U;
            s_ui_poll_last_err = XIAOTAI_OK;
        }
    }

    if (disp.poll == NULL && s_ui_pending_release) {
        xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
        if (xiaotai_ui_snapshot(&snap) == XIAOTAI_OK) {
            (void)service_pending_room_release(&snap, acted);
        }
    }

    if (disp.present != NULL && screen != NULL) {
        const bool first_pending = (screen->draws == 0U);
        bool local_painted = false;
        const xiaotai_err_t derr = xiaotai_live_screen_draw(screen, &local_painted);
        if (painted) *painted = local_painted;
        if (derr != XIAOTAI_OK) {
            const xiaotai_err_t prev = s_ui_draw_last_err;
            ++s_ui_draw_err_count;
            s_ui_draw_last_err = derr;
            if (should_log_repeated_error(s_ui_draw_err_count, derr, prev)) {
                if (derr == XIAOTAI_ERR_BUSY) {
                    XIAOTAI_LOGW(LIVE_UI_TAG, "display present busy: retry next tick (y=%u count=%" PRIu32 ")",
                                 (unsigned)screen->resume_y, s_ui_draw_err_count);
                } else {
                    XIAOTAI_LOGE(LIVE_UI_TAG, "display present failed: err=%d count=%" PRIu32,
                                 (int)derr, s_ui_draw_err_count);
                }
            }
            return derr;
        }
        if (s_ui_draw_err_count > 0U) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "display present recovered after %" PRIu32 " errors", s_ui_draw_err_count);
            s_ui_draw_err_count = 0U;
            s_ui_draw_last_err = XIAOTAI_OK;
        }
        if (first_pending && local_painted && screen->drawn) {
            XIAOTAI_LOGI(LIVE_UI_TAG, "first frame painted (%ux%u strip_rows=%u swap=%u)",
                         (unsigned)screen->config.width, (unsigned)screen->config.height,
                         (unsigned)screen->config.strip_rows, (unsigned)screen->config.swap_bytes);
        }
        return XIAOTAI_OK;
    }

    return perr;
}

static void live_ui_app_tick(void *ctx);

static void live_ui_app_run_step(void)
{
    const xiaotai_err_t serr = xiaotai_live_ui_step(s_ui_app_bound ? &s_ui_app_screen : NULL, NULL, NULL);
    if (serr == XIAOTAI_ERR_INVALID_STATE) {
        const xiaotai_err_t prev = s_ui_step_last_err;
        ++s_ui_step_err_count;
        s_ui_step_last_err = serr;
        if (should_log_repeated_error(s_ui_step_err_count, serr, prev)) {
            XIAOTAI_LOGW(LIVE_UI_TAG, "ui step invalid state: err=%d count=%" PRIu32,
                         (int)serr, s_ui_step_err_count);
        }
    } else if (serr == XIAOTAI_OK && s_ui_step_err_count > 0U) {
        s_ui_step_err_count = 0U;
        s_ui_step_last_err = XIAOTAI_OK;
    }
    const xiaotai_err_t terr = xiaotai_timer_start(LIVE_UI_STEP_PERIOD_MS, live_ui_app_tick, NULL, &s_ui_app_timer);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGE(LIVE_UI_TAG, "ui timer start failed: err=%d", (int)terr);
    }
}

static void live_ui_app_tick(void *ctx)
{
    (void)ctx;
    s_ui_app_timer = 0U;
    if (!xiaotai_framework_active()) return;
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!disp.present && !disp.poll) return;

    live_ui_app_run_step();
}

static xiaotai_err_t live_ui_app_init(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return XIAOTAI_ERR_INVALID_STATE;

    release_ui_app_resources();
    if (disp.present != NULL) {
        if (disp.width == 0U || disp.strip_rows == 0U) return XIAOTAI_ERR_INVALID_ARG;
        const size_t pixels = (size_t)disp.width * (size_t)disp.strip_rows;
        if (pixels / (size_t)disp.width != (size_t)disp.strip_rows ||
            pixels > SIZE_MAX / sizeof(uint16_t)) {
            return XIAOTAI_ERR_INVALID_SIZE;
        }
        s_ui_app_strip = (uint16_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, pixels, sizeof(uint16_t));
        if (!s_ui_app_strip) return XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t err = xiaotai_live_ui_bind_screen(&s_ui_app_screen, s_ui_app_strip);
        if (err != XIAOTAI_OK) {
            release_ui_app_resources();
            return err;
        }
        s_ui_app_bound = true;
    }
    return XIAOTAI_OK;
}

static void live_ui_app_start(void)
{
    xiaotai_live_display_t disp = {0};
    if (!xiaotai_live_ui_installed(&disp)) return;
    if (!disp.present && !disp.poll) return;

    live_ui_app_run_step();
}

static void live_ui_app_foreground(bool foreground)
{
    s_ui_app_foreground = foreground;
    if (foreground) {
        xiaotai_key_gesture_cancel_room_hold(&s_ui_gesture);
        s_ui_room_press_gen = 0U;
        if (s_ui_app_bound) xiaotai_live_screen_invalidate(&s_ui_app_screen);
        return;
    }
    s_ui_room_press_gen = 0U;
    release_mic_on_background(s_ui_app_bound ? &s_ui_app_screen : NULL);
}

xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_application_t app = {
        .name = "live_ui",
        .init = live_ui_app_init,
        .start = live_ui_app_start,
        .foreground = live_ui_app_foreground,
    };
    *out = app;
    return XIAOTAI_OK;
}
