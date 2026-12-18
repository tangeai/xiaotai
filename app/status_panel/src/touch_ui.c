// SPDX-License-Identifier: MIT
#include "xiaotai/touch_ui.h"

#include <string.h>

#include "status_panel_cjk.h"
#include "status_panel_font.h"

#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U)
#define CELL_ROWS (STATUS_PANEL_GLYPH_ROWS + 1U)

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

#define BACKGROUND rgb565(16, 24, 40)
#define TITLE_BACKGROUND rgb565(0, 112, 132)
#define BUTTON rgb565(52, 68, 96)
#define BUTTON_PRIMARY rgb565(0, 150, 90)
#define BUTTON_DIM rgb565(32, 40, 56)
#define TAB rgb565(28, 38, 58)
#define TAB_SELECTED rgb565(0, 112, 132)
#define OVERLAY rgb565(70, 40, 100)
#define YES rgb565(0, 150, 90)
#define NO rgb565(190, 50, 50)
#define WHITE rgb565(255, 255, 255)

static uint16_t ink(uint8_t tone)
{
    switch (tone) {
    case XIAOTAI_UI_INK_GOOD: return rgb565(96, 224, 128);
    case XIAOTAI_UI_INK_BAD: return rgb565(255, 96, 80);
    case XIAOTAI_UI_INK_QUIET: return rgb565(140, 152, 176);
    default: return rgb565(232, 232, 232);
    }
}

static const uint8_t *glyph(char c)
{
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    unsigned index = (unsigned char)c - STATUS_PANEL_FIRST_CHAR;
    if ((unsigned char)c < STATUS_PANEL_FIRST_CHAR || index >= STATUS_PANEL_GLYPHS) index = '?' - STATUS_PANEL_FIRST_CHAR;
    return status_panel_font[index];
}

static bool inside(const xiaotai_ui_rect_t *r, uint16_t x, uint16_t y)
{
    return x >= r->x && x < r->x + r->width && y >= r->y && y < r->y + r->height;
}

/* The next character of UTF-8 text; a broken sequence is U+FFFD. */
static uint32_t next_char(const char **cursor)
{
    const unsigned char *p = (const unsigned char *)*cursor;
    uint32_t c = 0xfffdU;
    unsigned n = 1;
    if (p[0] < 0x80U) c = p[0];
    else if ((p[0] & 0xe0U) == 0xc0U && (p[1] & 0xc0U) == 0x80U) {
        c = ((uint32_t)(p[0] & 0x1fU) << 6) | (p[1] & 0x3fU);
        n = 2;
    } else if ((p[0] & 0xf0U) == 0xe0U && (p[1] & 0xc0U) == 0x80U && (p[2] & 0xc0U) == 0x80U) {
        c = ((uint32_t)(p[0] & 0x0fU) << 12) | ((uint32_t)(p[1] & 0x3fU) << 6) | (p[2] & 0x3fU);
        n = 3;
    } else if ((p[0] & 0xf8U) == 0xf0U && (p[1] & 0xc0U) == 0x80U && (p[2] & 0xc0U) == 0x80U &&
               (p[3] & 0xc0U) == 0x80U) {
        c = 0x10000U;  /* beyond the glyphs (emoji and the like): drawn as '?' */
        n = 4;
    }
    *cursor += n;
    return c;
}

/* The text box: the 5x7 glyphs (times scale) stand on the Chinese glyphs'
 * baseline, which leaves two rows below it. */
static unsigned base_row(const xiaotai_ui_t *ui)
{
    const unsigned ascii = STATUS_PANEL_GLYPH_ROWS * ui->scale;
    return ascii > STATUS_PANEL_CJK_SIZE - 2U ? ascii : STATUS_PANEL_CJK_SIZE - 2U;
}

static unsigned text_height(const xiaotai_ui_t *ui)
{
    return base_row(ui) + 2U;
}

/* Pixels from one character's left edge to the next one's, and of the gap
 * that ends it. */
static unsigned advance(const xiaotai_ui_t *ui, uint32_t c, unsigned *gap)
{
    if (c >= 0x80U && status_panel_cjk_glyph(c)) {
        *gap = 2U;
        return STATUS_PANEL_CJK_SIZE + 2U;
    }
    *gap = ui->scale;
    return CELL_COLUMNS * ui->scale;
}

unsigned xiaotai_ui_text_width(const xiaotai_ui_t *ui, const char *text)
{
    if (!ui || !text) return 0;
    unsigned width = 0, gap = 0;
    for (const char *c = text; *c;) width += advance(ui, next_char(&c), &gap);
    return width - gap;
}

size_t xiaotai_ui_text_fit(const xiaotai_ui_t *ui, const char *text, unsigned width)
{
    if (!ui || !text) return 0;
    unsigned used = 0, gap = 0;
    const char *c = text;
    while (*c) {
        const char *at = c;
        const unsigned step = advance(ui, next_char(&c), &gap);
        if (used + step - gap > width) return (size_t)(at - text);
        used += step;
    }
    return (size_t)(c - text);
}

typedef struct {
    uint32_t cjk, missing;
} text_count_t;

/* One row of text: the row of glyph pixels at y_in_text (from the text box's
 * top) from x0, clipped to [x0, limit). count (may be NULL) gets each
 * character once, on the box's top row. */
static void text_row_zoom(const xiaotai_ui_t *ui, uint16_t *row, const char *text, unsigned x0, unsigned limit,
                          unsigned y_in_text, uint16_t color, text_count_t *count, unsigned zoom)
{
    const unsigned scale = ui->scale, base = base_row(ui);
    const bool first = !y_in_text;
    y_in_text /= zoom;
    const unsigned ascii_top = base - STATUS_PANEL_GLYPH_ROWS * scale;
    const unsigned cjk_top = base + 2U - STATUS_PANEL_CJK_SIZE;
    for (const char *c = text; *c && x0 < limit;) {
        const uint32_t code = next_char(&c);
        const uint8_t *cjk = code >= 0x80U ? status_panel_cjk_glyph(code) : NULL;
        unsigned gap;
        const unsigned step = advance(ui, code, &gap);
        if (count && first && code >= 0x80U) {
            if (cjk) ++count->cjk;
            else ++count->missing;
        }
        if (cjk) {
            if (y_in_text >= cjk_top && y_in_text - cjk_top < STATUS_PANEL_CJK_SIZE) {
                const unsigned r = y_in_text - cjk_top;
                const unsigned bits = ((unsigned)cjk[2U * r] << 8) | cjk[2U * r + 1U];
                for (unsigned gx = 0; bits && gx < STATUS_PANEL_CJK_SIZE; ++gx)
                    for (unsigned k = 0; (bits & (0x8000U >> gx)) && k < zoom; ++k)
                        if (x0 + gx * zoom + k < limit) row[x0 + gx * zoom + k] = color;
            }
        } else if (y_in_text >= ascii_top && (y_in_text - ascii_top) / scale < STATUS_PANEL_GLYPH_ROWS) {
            const uint8_t bits = glyph(code < 0x80U ? (char)code : '?')[(y_in_text - ascii_top) / scale];
            for (unsigned gx = 0; bits && gx < STATUS_PANEL_GLYPH_COLUMNS; ++gx) {
                if (!(bits & (0x10u >> gx))) continue;
                for (unsigned k = 0; k < scale * zoom; ++k) {
                    const unsigned x = x0 + gx * scale * zoom + k;
                    if (x < limit) row[x] = color;
                }
            }
        }
        x0 += step * zoom;
    }
}

static void text_row(const xiaotai_ui_t *ui, uint16_t *row, const char *text, unsigned x0, unsigned limit,
                     unsigned y_in_text, uint16_t color, text_count_t *count)
{
    text_row_zoom(ui, row, text, x0, limit, y_in_text, color, count, 1U);
}

/* A filled box with its label centred, on the screen row y. */
static void box_row(const xiaotai_ui_t *ui, uint16_t *row, const xiaotai_ui_rect_t *r, uint16_t y, uint16_t fill,
                    const char *label, uint16_t color, text_count_t *count)
{
    if (y < r->y || y >= r->y + r->height) return;
    for (unsigned x = r->x; x < (unsigned)r->x + r->width; ++x) row[x] = fill;
    const unsigned glyph_h = text_height(ui);
    const unsigned top = r->y + (r->height > glyph_h ? (r->height - glyph_h) / 2U : 0U);
    if (y < top) return;
    const unsigned w = xiaotai_ui_text_width(ui, label);
    const unsigned x0 = r->x + (r->width > w ? (r->width - w) / 2U : 0U);
    text_row(ui, row, label, x0, (unsigned)r->x + r->width, y - top, color, count);
}

/* The rectangles of the shown view's buttons that are not empty, in order. */
static unsigned buttons(const xiaotai_ui_t *ui, const xiaotai_ui_view_t *view, xiaotai_ui_rect_t *rects,
                        unsigned *index)
{
    unsigned n = 0;
    for (unsigned i = 0; i < XIAOTAI_UI_BUTTONS; ++i)
        if (view->buttons[i].action) index[n++] = i;
    if (!n) return 0;
    const unsigned gap = 6U * ui->scale;
    const unsigned w = (ui->row.width - (n + 1U) * gap) / n;
    for (unsigned k = 0; k < n; ++k)
        rects[k] = (xiaotai_ui_rect_t){(uint16_t)(ui->row.x + gap + k * (w + gap)), ui->row.y, (uint16_t)w,
                                       ui->row.height};
    return n;
}

/* The tabs shown: those up to the first without a label (at least one). */
static unsigned tab_count(const xiaotai_ui_view_t *v)
{
    unsigned n = 0;
    while (n < XIAOTAI_UI_TABS && v->tabs[n][0]) ++n;
    return n ? n : 1U;
}

static xiaotai_ui_rect_t tab_rect(const xiaotai_ui_t *ui, const xiaotai_ui_view_t *v, unsigned i)
{
    const unsigned w = ui->tabbar.width / tab_count(v);
    return (xiaotai_ui_rect_t){(uint16_t)(ui->tabbar.x + i * w + 1U), ui->tabbar.y, (uint16_t)(w - 2U),
                               ui->tabbar.height};
}

static void overlay_rects(const xiaotai_ui_t *ui, xiaotai_ui_rect_t *yes, xiaotai_ui_rect_t *no)
{
    const xiaotai_ui_rect_t *o = &ui->overlay;
    const unsigned gap = 8U * ui->scale, half = o->height / 2U;
    const unsigned w = (o->width - 3U * gap) / 2U;
    const unsigned h = half > gap ? half - gap : half;
    *yes = (xiaotai_ui_rect_t){(uint16_t)(o->x + gap), (uint16_t)(o->y + half), (uint16_t)w, (uint16_t)h};
    *no = (xiaotai_ui_rect_t){(uint16_t)(o->x + 2U * gap + w), (uint16_t)(o->y + half), (uint16_t)w, (uint16_t)h};
}

static void paint_row(const xiaotai_ui_t *ui, const xiaotai_ui_view_t *v, uint16_t *row, uint16_t y, text_count_t *count)
{
    const uint16_t width = ui->config.width;
    for (uint16_t x = 0; x < width; ++x) row[x] = BACKGROUND;
    const unsigned glyph_h = text_height(ui);
    if (inside(&ui->title, 0, y)) {
        for (uint16_t x = 0; x < width; ++x) row[x] = TITLE_BACKGROUND;
        const unsigned top = (ui->title.height - glyph_h) / 2U;
        if (y >= top) text_row(ui, row, v->title, 4U * ui->scale, width, y - top, WHITE, count);
    } else if (inside(&ui->lines, 0, y)) {
        unsigned i = (y - ui->lines.y) / ui->line_height;
        if (i < XIAOTAI_UI_LINES) {
            if (i && v->lines[i - 1U].big) --i; /* the lower half of a big line */
            const unsigned zoom = v->lines[i].big && i + 1U < XIAOTAI_UI_LINES ? 2U : 1U;
            const unsigned band = zoom * ui->line_height, h = zoom * glyph_h;
            const unsigned top = ui->lines.y + i * ui->line_height + (band > h ? (band - h) / 2U : 0U);
            if (y >= top && y < top + h)
                text_row_zoom(ui, row, v->lines[i].text, 4U * ui->scale, width, y - top, ink(v->lines[i].ink), count,
                              zoom);
        }
    } else if (inside(&ui->row, 0, y)) {
        xiaotai_ui_rect_t rects[XIAOTAI_UI_BUTTONS];
        unsigned index[XIAOTAI_UI_BUTTONS];
        const unsigned n = buttons(ui, v, rects, index);
        for (unsigned k = 0; k < n; ++k) {
            const xiaotai_ui_button_t *b = &v->buttons[index[k]];
            box_row(ui, row, &rects[k], y, b->disabled ? BUTTON_DIM : b->primary ? BUTTON_PRIMARY : BUTTON, b->label,
                    b->disabled ? ink(XIAOTAI_UI_INK_QUIET) : WHITE, count);
        }
    } else if (inside(&ui->tabbar, 0, y)) {
        for (unsigned i = 0, n = tab_count(v); i < n; ++i) {
            const xiaotai_ui_rect_t r = tab_rect(ui, v, i);
            box_row(ui, row, &r, y, i == v->tab ? TAB_SELECTED : TAB, v->tabs[i], WHITE, count);
        }
    }
    if (v->overlay && inside(&ui->overlay, ui->overlay.x, y)) {
        const xiaotai_ui_rect_t *o = &ui->overlay;
        for (unsigned x = o->x; x < (unsigned)o->x + o->width; ++x) row[x] = OVERLAY;
        const unsigned half = o->height / 2U;
        const unsigned top = o->y + (half > glyph_h ? (half - glyph_h) / 2U : 0U);
        if (y >= top && y < o->y + half) {
            const unsigned w = xiaotai_ui_text_width(ui, v->overlay_text);
            text_row(ui, row, v->overlay_text, o->x + (o->width > w ? (o->width - w) / 2U : 0U),
                     (unsigned)o->x + o->width, y - top, WHITE, count);
        }
        xiaotai_ui_rect_t yes, no;
        overlay_rects(ui, &yes, &no);
        box_row(ui, row, &yes, y, YES, v->overlay_yes, WHITE, count);
        box_row(ui, row, &no, y, NO, v->overlay_no, WHITE, count);
    }
}

xiaotai_err_t xiaotai_ui_init(xiaotai_ui_t *ui, const xiaotai_status_panel_config_t *config)
{
    if (!ui || !config || !config->strip || !config->present || !config->strip_rows || config->width < 240U ||
        config->height < 160U)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(ui, 0, sizeof *ui);
    ui->config = *config;
    const uint16_t w = config->width, h = config->height;
    ui->scale = w >= 400U && h >= 300U ? 2U : 1U;
    const uint16_t cell = (uint16_t)(CELL_ROWS * ui->scale), gap = (uint16_t)(4U * ui->scale);
    ui->title = (xiaotai_ui_rect_t){0, 0, w, (uint16_t)(2U * cell)};
    ui->tabbar = (xiaotai_ui_rect_t){0, (uint16_t)(h - 3U * cell), w, (uint16_t)(3U * cell)};
    ui->row = (xiaotai_ui_rect_t){0, (uint16_t)(ui->tabbar.y - gap - 3U * cell), w, (uint16_t)(3U * cell)};
    const uint16_t top = (uint16_t)(ui->title.height + gap);
    const uint16_t bottom = (uint16_t)(ui->row.y - gap);
    ui->lines = (xiaotai_ui_rect_t){0, top, w, (uint16_t)(bottom > top ? (unsigned)bottom - top : 0U)};
    ui->line_height = (uint16_t)(ui->lines.height / XIAOTAI_UI_LINES);
    if (ui->line_height < cell) return XIAOTAI_ERR_INVALID_ARG;
    ui->overlay = (xiaotai_ui_rect_t){(uint16_t)(w / 16U), (uint16_t)(ui->lines.y + ui->line_height),
                                      (uint16_t)(w - w / 8U), (uint16_t)(5U * cell)};
    return XIAOTAI_OK;
}

void xiaotai_ui_invalidate(xiaotai_ui_t *ui)
{
    if (ui) ui->drawn = false;
}

xiaotai_err_t xiaotai_ui_draw(xiaotai_ui_t *ui, const xiaotai_ui_view_t *view, bool *painted)
{
    if (painted) *painted = false;
    if (!ui || !view || !ui->scale) return XIAOTAI_ERR_INVALID_ARG;
    if (ui->drawn && !memcmp(&ui->shown, view, sizeof *view)) return XIAOTAI_OK;
    const xiaotai_status_panel_config_t *c = &ui->config;
    text_count_t count = {0, 0};
    for (uint16_t y = 0; y < c->height;) {
        const uint16_t rows = (uint16_t)(c->height - y < c->strip_rows ? c->height - y : c->strip_rows);
        for (uint16_t r = 0; r < rows; ++r) {
            uint16_t *row = c->strip + (size_t)r * c->width;
            paint_row(ui, view, row, (uint16_t)(y + r), &count);
            if (c->swap_bytes)
                for (uint16_t x = 0; x < c->width; ++x) row[x] = (uint16_t)((row[x] >> 8) | (row[x] << 8));
        }
        const xiaotai_status_panel_area_t area = {0, y, c->width, rows};
        ++ui->presents;
        const xiaotai_err_t err = c->present(&area, c->strip, c->ctx);
        if (err != XIAOTAI_OK) {
            ++ui->failures;
            ui->drawn = false;
            return err;
        }
        y = (uint16_t)(y + rows);
    }
    memcpy(&ui->shown, view, sizeof *view);
    ui->drawn = true;
    ++ui->draws;
    ui->cjk_drawn += count.cjk;
    ui->missing_drawn += count.missing;
    ui->cjk_shown = (uint16_t)(count.cjk > 0xffffU ? 0xffffU : count.cjk);
    ui->missing_shown = (uint16_t)(count.missing > 0xffffU ? 0xffffU : count.missing);
    if (painted) *painted = true;
    return XIAOTAI_OK;
}

uint16_t xiaotai_ui_hit(const xiaotai_ui_t *ui, uint16_t x, uint16_t y)
{
    if (!ui || !ui->drawn) return XIAOTAI_UI_NONE;
    const xiaotai_ui_view_t *v = &ui->shown;
    if (v->overlay) {
        xiaotai_ui_rect_t yes, no;
        overlay_rects(ui, &yes, &no);
        if (inside(&yes, x, y)) return XIAOTAI_UI_OVERLAY_YES;
        if (inside(&no, x, y)) return XIAOTAI_UI_OVERLAY_NO;
        return XIAOTAI_UI_NONE;
    }
    for (unsigned i = 0, n = tab_count(v); i < n; ++i) {
        const xiaotai_ui_rect_t r = tab_rect(ui, v, i);
        if (inside(&r, x, y)) return (uint16_t)(XIAOTAI_UI_TAB0 + i);
    }
    xiaotai_ui_rect_t rects[XIAOTAI_UI_BUTTONS];
    unsigned index[XIAOTAI_UI_BUTTONS];
    const unsigned n = buttons(ui, v, rects, index);
    for (unsigned k = 0; k < n; ++k) {
        const xiaotai_ui_button_t *b = &v->buttons[index[k]];
        if (inside(&rects[k], x, y)) return b->disabled ? XIAOTAI_UI_NONE : b->action;
    }
    return XIAOTAI_UI_NONE;
}

bool xiaotai_ui_frame_row(const xiaotai_ui_t *ui, uint16_t y, uint16_t *row)
{
    if (!ui || !row || !ui->drawn || y >= ui->config.height) return false;
    paint_row(ui, &ui->shown, row, y, NULL);
    return true;
}

bool xiaotai_ui_has_cjk(void)
{
    return status_panel_cjk_present();
}
