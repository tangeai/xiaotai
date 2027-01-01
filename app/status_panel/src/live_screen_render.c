// SPDX-License-Identifier: MIT
#include "live_screen_internal.h"
#include "binding_qr.h"
#include <string.h>
#include "status_panel_font.h"
#include "classic_glyphs.h"

#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U)
#define LINE_HEIGHT (STATUS_PANEL_GLYPH_ROWS + 2U)
#define TITLE_HEIGHT (64U - XIAOTAI_LIVE_SCREEN_LINES * LINE_HEIGHT)

/* The compact font has no wide glyphs. Keep the status legible even if a
 * display name or caption cannot be represented by the 5x7 character set. */
bool panel_live_compact_text(const char *text)
{
    for (; *text; ++text) {
        if ((*text < ' ' || *text > '_') && (*text < 'a' || *text > 'z')) return false;
    }
    return true;
}

/* Centre whole 5x7 cells, preserving the four-pixel margin at 128 columns. */
unsigned panel_live_text_columns(uint16_t width)
{
    const unsigned cells = width / CELL_COLUMNS;
    return cells < XIAOTAI_LIVE_SCREEN_TEXT_MAX ? cells : XIAOTAI_LIVE_SCREEN_TEXT_MAX - 1U;
}

unsigned panel_live_wrap_lines(const xiaotai_live_screen_t *s, xiaotai_live_screen_view_t *v, unsigned first,
                               unsigned count, const char *text)
{
    const unsigned columns = panel_live_text_columns(s->config.width);
    while (count && first < XIAOTAI_LIVE_SCREEN_LINES && *text) {
        size_t n = 0;
        while (n < columns && text[n]) ++n;
        memcpy(v->lines[first++].text, text, n);
        text += n;
        --count;
    }
    return first;
}

/* Hand-drawn 11x12 cells for this fixed notice only. The fallback is also
 * built without the optional CJK font. Leave the network header intact. */
static const uint16_t notice_glyphs[][12] = {
    {0x23c, 0x124, 0x024, 0x047, 0x700, 0x17e, 0x122, 0x124, 0x118, 0x198, 0x166, 0x081}, /* 设 */
    {0x080, 0x1fc, 0x288, 0x470, 0x18c, 0x603, 0x1fc, 0x124, 0x1fc, 0x124, 0x1fc, 0x104}, /* 备 */
    {0x000, 0x3fe, 0x002, 0x002, 0x202, 0x3fe, 0x202, 0x200, 0x200, 0x201, 0x201, 0x1fe}, /* 已 */
    {0x21f, 0x389, 0x489, 0x3d3, 0x2ca, 0x3d2, 0x2df, 0x3c2, 0x2df, 0x2c2, 0x2c2, 0x4c2}, /* 解 */
    {0x220, 0x277, 0x525, 0x725, 0x275, 0x226, 0x525, 0x775, 0x025, 0x126, 0x644, 0x084}, /* 绑 */
    {0x000, 0x7ff, 0x020, 0x020, 0x020, 0x13e, 0x120, 0x120, 0x120, 0x120, 0x7ff, 0x000}, /* 正 */
    {0x040, 0x040, 0x7ff, 0x080, 0x108, 0x108, 0x27f, 0x508, 0x108, 0x108, 0x17f, 0x100}, /* 在 */
    {0x104, 0x7ff, 0x104, 0x08a, 0x509, 0x27f, 0x108, 0x208, 0x514, 0x114, 0x122, 0x641}, /* 获 */
    {0x7e0, 0x25f, 0x251, 0x3d1, 0x251, 0x24a, 0x3ca, 0x244, 0x2e4, 0x74a, 0x051, 0x060}, /* 取 */
    {0x020, 0x020, 0x3fe, 0x202, 0x000, 0x1fc, 0x020, 0x13c, 0x120, 0x1a0, 0x260, 0x41f}, /* 定 */
    {0x000, 0x7de, 0x102, 0x112, 0x212, 0x3d2, 0x65f, 0x241, 0x25d, 0x3c1, 0x201, 0x006}, /* 码 */
};

static void notice_row(unsigned width, unsigned y, uint16_t *row)
{
    static const uint8_t lines[][5] = {{0, 1, 2, 3, 4}, {5, 6, 7, 8}, {4, 9, 10}};
    if (y < 13 || y >= 61) return;
    const unsigned line = (y - 13) / 16, scan = (y - 13) % 16;
    if (scan >= 12) return;
    const unsigned count = 5 - line;
    const unsigned start = (width - (line ? count * 12 : 61)) / 2;
    for (unsigned i = 0; i < count; ++i) {
        const uint16_t bits = notice_glyphs[lines[line][i]][scan];
        for (unsigned x = 0; x < 11; ++x)
            if (bits & (1024U >> x)) row[start + i * 12 + x] = UINT16_MAX;
    }
    /* The comma occupies the last two columns on the narrowest screen. */
    if (!line && scan >= 9) row[start + (scan == 11 ? 59 : 60)] = UINT16_MAX;
}

static void centered(uint16_t *row, const char *text, unsigned scan, unsigned scale)
{
    if (scan >= 7 * scale) return;
    unsigned span = (unsigned)strlen(text) * CELL_COLUMNS * scale;
    unsigned x = span < 128 ? (128 - span) / 2 : 0;
    if (scale == 1) {
        status_panel_font_row(row + x, 128 - x, text, scan);
        return;
    }
    while (*text && x + 5 * scale <= 128) {
        const unsigned bits = status_panel_font_glyph((unsigned char)*text++)[scan / scale];
        for (unsigned i = 0; i < 5 * scale; ++i)
            if (bits & (16U >> (i / scale))) row[x + i] = UINT16_MAX;
        x += CELL_COLUMNS * scale;
    }
}

/* Only fixed, three-byte UTF-8 glyphs. Dynamic content stays on the bounded text path. */
static void label_row(uint16_t *row, const char *label, unsigned scan)
{
    if (!label || scan >= 16) return;
    const size_t len = strlen(label);
    if (len > 8 * 3 || len % 3 != 0) return;
    unsigned left = 64 - (unsigned)(len / 3) * 8;
    for (; *label; label += 3, left += 16) {
        for (size_t i = 0; i < sizeof classic_bits / sizeof classic_bits[0]; ++i) {
            if (memcmp(classic_chars + 3 * i, label, 3)) continue;
            const unsigned bits = classic_bits[i][scan];
            for (unsigned j = 0; j < 16; ++j)
                if (bits & (0x8000U >> j)) row[left + j] = UINT16_MAX;
            break;
        }
    }
}

static const char *classic_label(const char *s)
{
    if (!strcmp(s, "AI LISTENING")) return "请说话";
    if (!strcmp(s, "AI SPEAKING")) return "正在回答";
    if (!strcmp(s, "AI THINKING")) return "正在思考";
    if (!strcmp(s, "AI ENDING")) return "正在结束";
    if (!strcmp(s, "AI CONNECTING") || !strcmp(s, "CALL CONNECTING")) return "正在连接";
    if (!strcmp(s, "INCOMING CALL")) return "来电";
    if (!strcmp(s, "IN CALL")) return "通话中";
    if (!strcmp(s, "WI-FI SETUP")) return "手机连接热点";
    if (!strcmp(s, "WI-FI CONNECTING")) return "连接中";
    if (!strcmp(s, "CHECK WI-FI SETTINGS")) return "连接失败请重试";
    if (!strcmp(s, "SAVING WI-FI")) return "正在保存";
    if (!strcmp(s, "SAVED - RESTARTING")) return "正在重启";
    if (!strcmp(s, "NOT BOUND")) return "未绑定";
    if (!strcmp(s, "BIND FAILED")) return "绑定失败";
    if (!strcmp(s, "BIND CANCELLED")) return "取消绑定";
    return NULL;
}

static void classic_row(const xiaotai_live_screen_view_t *v, unsigned y, uint16_t *row)
{
    const char *status = v->lines[0].text;
    if (y < 13) {
        /* Product names can contain spaces; only the final gap precedes network status. */
        const char *right = NULL;
        for (const char *p = v->title; *p; ++p)
            if (p[0] == ' ' && p[1] == ' ') right = p;
        const unsigned inset = 3;
        unsigned left_width = right ? (unsigned)(right - v->title) * CELL_COLUMNS : 128 - 2 * inset;
        status_panel_font_row(row + inset, left_width, v->title, y - 3);
        if (right) {
            right += 2;
            unsigned span = (unsigned)strlen(right) * CELL_COLUMNS;
            /* The last cell already has one blank trailing column. */
            status_panel_font_row(row + 128 - inset + 1 - span, span, right, y - 3);
        }
    } else if (y == 13) {
        memset(row, 0xff, 128 * sizeof *row);
    } else if (!strcmp(status, "BOUND")) {
        centered(row, v->lines[2].text, y - 20, 2);
        centered(row, v->lines[3].text, y - 38, 1);
        label_row(row, v->lines[1].text[0] ? "待机" : "已绑定", y - 48);
    } else if (v->ai_visible && !v->lines[1].text[0] && strcmp(status, "AI ACTIVE")) {
        label_row(row, classic_label(status), y - 24);
        if (!strcmp(status, "AI SPEAKING")) {
            static const uint8_t bars[] = {4, 8, 10, 11, 14, 5, 6, 9, 12};
            for (unsigned i = 0; i < sizeof bars; ++i)
                if (y < 60 && y >= 60U - bars[i]) memset(row + 30 + 8 * i, 0xff, 4 * sizeof *row);
        } else if (y >= 52 && y < 58) {
            memset(row + 50, 0xff, 6 * sizeof *row);
            if (y >= 53 && y < 56) {
                memset(row + 63, 0xff, 3 * sizeof *row);
                memset(row + 75, 0xff, 3 * sizeof *row);
            }
        }
    } else {
        const char *label = classic_label(status);
        if (label && !v->lines[4].text[0]) {
            const bool detail = v->lines[1].text[0] || v->lines[3].text[0];
            label_row(row, label, y - (detail ? 17 : 26));
            for (unsigned i = 1; i <= 3; ++i) centered(row, v->lines[i].text, y - 26 - i * 9, 1);
        } else {
            y -= 15;
            if (y < 48) centered(row, v->lines[y / 8].text, y % 8, 1);
        }
    }
}

static void render_row(uint16_t width, const xiaotai_live_screen_view_t *v, const binding_qr_t *qr,
                       unsigned y, uint16_t *row)
{
    const unsigned qr_width = qr->side + 2U * BIND_QR_BORDER;
    const unsigned margin = (width - panel_live_text_columns(width) * CELL_COLUMNS) / 2U;
    memset(row, 0, width * sizeof *row);
    if (width == 128 && !v->remote_unbind && !v->binding_code && strcmp(v->lines[0].text, "BIND CODE")) {
        classic_row(v, y, row);
    } else if (v->remote_unbind && y >= TITLE_HEIGHT) {
        notice_row(width, y, row);
    } else if (v->binding_code && y >= 64 - qr_width) {
        const unsigned scan = y - (64 - qr_width);
        const unsigned left = (width - qr_width) / 2;
        for (unsigned x = 0; x < qr_width; ++x) {
            const unsigned i = x - BIND_QR_BORDER, j = scan - BIND_QR_BORDER;
            if (i >= qr->side || j >= qr->side || !(qr->rows[j][i / 8] & (1U << (i % 8))))
                row[left + x] = UINT16_MAX;
        }
    } else if (v->binding_code && (v->lines[2].text[0] || qr->side > 25U)) {
        /* Reserve the full quiet zone. Larger symbols leave room for just
         * the code and expiry when both are present. */
        const unsigned first = qr_width > 37U && v->lines[2].text[0] ? 1U : 0U;
        const unsigned band = qr_width == 33U ? 10U : 9U;
        if (first + y / band >= 3U) return;
        const char *text = v->lines[first + y / band].text;
        const unsigned span = (unsigned)strlen(text) * CELL_COLUMNS;
        const unsigned left = span < width ? (width - span) / 2 : 0;
        status_panel_font_row(row + left, width - left, text, y % band);
    } else if (y < TITLE_HEIGHT) {
        status_panel_font_row(row + margin, width - margin, v->title, y);
    } else {
        y -= TITLE_HEIGHT;
        status_panel_font_row(row + margin, width - margin, v->lines[y / LINE_HEIGHT].text, y % LINE_HEIGHT);
    }
}

static xiaotai_err_t check_config(const xiaotai_live_screen_config_t *cfg)
{
    if (!cfg || !cfg->strip || !cfg->present || !cfg->strip_rows) return XIAOTAI_ERR_INVALID_ARG;
    return panel_live_check_geometry(cfg->width, cfg->height, cfg->dual_eyes);
}

xiaotai_err_t xiaotai_live_screen_init(xiaotai_live_screen_t *screen, const xiaotai_live_screen_config_t *config)
{
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = check_config(config);
    if (err != XIAOTAI_OK) return err;
    memset(screen, 0, sizeof *screen);
    screen->config = *config;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw_snapshot(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                                bool *painted)
{
    if (painted) *painted = false;
    if (!screen || !snap) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t valid = check_config(&screen->config);
    if (valid != XIAOTAI_OK) return valid;

    xiaotai_live_screen_view_t view = {0};
    panel_live_project(screen, snap, &view);
    char url[BIND_QR_MAX_BYTES + 1U];
    const size_t length = view.binding_code ?
        binding_url(url, panel_live_bind_base_url(), view.lines[1].text) : 0;
    view.binding_code = length != 0;
    if (screen->drawn && !screen->in_progress && !memcmp(&view, &screen->shown, sizeof view)) {
        if (length) panel_live_wipe_bytes(url, length);
        panel_live_wipe_bytes(&view, sizeof view);
        return XIAOTAI_OK;
    }

    if (!screen->in_progress || memcmp(&view, &screen->pending_view, sizeof view)) {
        screen->pending_view = view;
        screen->resume_y = 0U;
    }
    const xiaotai_live_screen_config_t *cfg = &screen->config;
    binding_qr_t qr = {0};
    if (view.binding_code) {
        binding_qr(url, (unsigned)length, &qr);
        panel_live_wipe_bytes(url, length);
    }
    uint16_t y = screen->resume_y;
    while (y < cfg->height) {
        uint16_t rows = cfg->strip_rows;
        if (y + rows > cfg->height) rows = (uint16_t)(cfg->height - y);
        for (uint16_t r = 0U; r < rows; ++r)
            render_row(cfg->width, &view, &qr, y + r, cfg->strip + (size_t)r * cfg->width);

        const xiaotai_live_screen_area_t area = {0U, y, cfg->width, rows};
        const xiaotai_err_t err = cfg->present(&area, cfg->strip, cfg->ctx);
        ++screen->presents;
        if (err != XIAOTAI_OK) {
            ++screen->failures;
            if (err == XIAOTAI_ERR_BUSY) {
                screen->in_progress = true;
                screen->resume_y = y;
            } else {
                xiaotai_live_screen_invalidate(screen);
            }
            panel_live_wipe_bytes(&view, sizeof view);
            return err;
        }
        y = (uint16_t)(y + rows);
    }
    screen->shown = view;
    panel_live_wipe_bytes(&view, sizeof view);
    panel_live_wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->in_progress = false;
    screen->resume_y = 0U;
    screen->drawn = true;
    ++screen->draws;
    if (painted) *painted = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_screen_draw(xiaotai_live_screen_t *screen, bool *painted)
{
    if (painted) *painted = false;
    if (!screen) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_ui_snapshot_t snap = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof snap};
    const xiaotai_err_t err = panel_live_snapshot(&snap);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_live_screen_draw_snapshot(screen, &snap, painted);
}

void xiaotai_live_screen_invalidate(xiaotai_live_screen_t *screen)
{
    if (!screen) return;
    panel_live_wipe_bytes(&screen->shown, sizeof screen->shown);
    panel_live_wipe_bytes(&screen->pending_view, sizeof screen->pending_view);
    screen->drawn = false;
    screen->in_progress = false;
    screen->resume_y = 0U;
}
