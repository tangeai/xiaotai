// SPDX-License-Identifier: MIT
#include "xiaotai/touch_ui.h"

#include <string.h>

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

static unsigned text_width(const xiaotai_ui_t *ui, const char *text)
{
    const size_t n = strlen(text);
    return n ? (unsigned)n * CELL_COLUMNS * ui->scale - ui->scale : 0U;
}

/* One row of text: the row of glyph pixels at y_in_text (from the text's top)
 * from x0, clipped to [x0, limit). */
static void text_row(const xiaotai_ui_t *ui, uint16_t *row, const char *text, unsigned x0, unsigned limit,
                     unsigned y_in_text, uint16_t color)
{
    const unsigned scale = ui->scale;
    const unsigned glyph_row = y_in_text / scale;
    if (glyph_row >= STATUS_PANEL_GLYPH_ROWS) return;
    for (const char *c = text; *c && x0 < limit; ++c, x0 += CELL_COLUMNS * scale) {
        const uint8_t bits = glyph(*c)[glyph_row];
        for (unsigned gx = 0; bits && gx < STATUS_PANEL_GLYPH_COLUMNS; ++gx) {
            if (!(bits & (0x10u >> gx))) continue;
            for (unsigned s = 0; s < scale; ++s) {
                const unsigned x = x0 + gx * scale + s;
                if (x < limit) row[x] = color;
            }
        }
    }
}

/* A filled box with its label centred, on the screen row y. */
static void box_row(const xiaotai_ui_t *ui, uint16_t *row, const xiaotai_ui_rect_t *r, uint16_t y, uint16_t fill,
                    const char *label, uint16_t color)
{
    if (y < r->y || y >= r->y + r->height) return;
    for (unsigned x = r->x; x < (unsigned)r->x + r->width; ++x) row[x] = fill;
    const unsigned glyph_h = STATUS_PANEL_GLYPH_ROWS * ui->scale;
    const unsigned top = r->y + (r->height > glyph_h ? (r->height - glyph_h) / 2U : 0U);
    if (y < top) return;
    const unsigned w = text_width(ui, label);
    const unsigned x0 = r->x + (r->width > w ? (r->width - w) / 2U : 0U);
    text_row(ui, row, label, x0, (unsigned)r->x + r->width, y - top, color);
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

static xiaotai_ui_rect_t tab_rect(const xiaotai_ui_t *ui, unsigned i)
{
    const unsigned w = ui->tabbar.width / XIAOTAI_UI_TABS;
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

static void paint_row(const xiaotai_ui_t *ui, const xiaotai_ui_view_t *v, uint16_t *row, uint16_t y)
{
    const uint16_t width = ui->config.width;
    for (uint16_t x = 0; x < width; ++x) row[x] = BACKGROUND;
    const unsigned glyph_h = STATUS_PANEL_GLYPH_ROWS * ui->scale;
    if (inside(&ui->title, 0, y)) {
        for (uint16_t x = 0; x < width; ++x) row[x] = TITLE_BACKGROUND;
        const unsigned top = (ui->title.height - glyph_h) / 2U;
        if (y >= top) text_row(ui, row, v->title, 4U * ui->scale, width, y - top, WHITE);
    } else if (inside(&ui->lines, 0, y)) {
        const unsigned i = (y - ui->lines.y) / ui->line_height;
        if (i < XIAOTAI_UI_LINES) {
            const unsigned top = ui->lines.y + i * ui->line_height + (ui->line_height - glyph_h) / 2U;
            if (y >= top) text_row(ui, row, v->lines[i].text, 4U * ui->scale, width, y - top, ink(v->lines[i].ink));
        }
    } else if (inside(&ui->row, 0, y)) {
        xiaotai_ui_rect_t rects[XIAOTAI_UI_BUTTONS];
        unsigned index[XIAOTAI_UI_BUTTONS];
        const unsigned n = buttons(ui, v, rects, index);
        for (unsigned k = 0; k < n; ++k) {
            const xiaotai_ui_button_t *b = &v->buttons[index[k]];
            box_row(ui, row, &rects[k], y, b->disabled ? BUTTON_DIM : b->primary ? BUTTON_PRIMARY : BUTTON, b->label,
                    b->disabled ? ink(XIAOTAI_UI_INK_QUIET) : WHITE);
        }
    } else if (inside(&ui->tabbar, 0, y)) {
        for (unsigned i = 0; i < XIAOTAI_UI_TABS; ++i) {
            const xiaotai_ui_rect_t r = tab_rect(ui, i);
            box_row(ui, row, &r, y, i == v->tab ? TAB_SELECTED : TAB, v->tabs[i], WHITE);
        }
    }
    if (v->overlay && inside(&ui->overlay, ui->overlay.x, y)) {
        const xiaotai_ui_rect_t *o = &ui->overlay;
        for (unsigned x = o->x; x < (unsigned)o->x + o->width; ++x) row[x] = OVERLAY;
        const unsigned half = o->height / 2U;
        const unsigned top = o->y + (half > glyph_h ? (half - glyph_h) / 2U : 0U);
        if (y >= top && y < o->y + half) {
            const unsigned w = text_width(ui, v->overlay_text);
            text_row(ui, row, v->overlay_text, o->x + (o->width > w ? (o->width - w) / 2U : 0U),
                     (unsigned)o->x + o->width, y - top, WHITE);
        }
        xiaotai_ui_rect_t yes, no;
        overlay_rects(ui, &yes, &no);
        box_row(ui, row, &yes, y, YES, v->overlay_yes, WHITE);
        box_row(ui, row, &no, y, NO, v->overlay_no, WHITE);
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
    for (uint16_t y = 0; y < c->height;) {
        const uint16_t rows = (uint16_t)(c->height - y < c->strip_rows ? c->height - y : c->strip_rows);
        for (uint16_t r = 0; r < rows; ++r) {
            uint16_t *row = c->strip + (size_t)r * c->width;
            paint_row(ui, view, row, (uint16_t)(y + r));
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
    for (unsigned i = 0; i < XIAOTAI_UI_TABS; ++i) {
        const xiaotai_ui_rect_t r = tab_rect(ui, i);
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
