// SPDX-License-Identifier: MIT
#include "xiaotai/status_panel.h"

#include <string.h>

#include "status_panel_font.h"

#define LINES XIAOTAI_DESK_STATUS_LINES
#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U) /* one column apart */
#define CELL_ROWS (STATUS_PANEL_GLYPH_ROWS + 1U)

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b)
{
    return (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
}

#define BACKGROUND rgb565(16, 24, 40)
#define TITLE_BACKGROUND rgb565(0, 112, 132)
#define BUTTON_BACKGROUND rgb565(232, 120, 32)

static uint16_t ink(uint8_t tone)
{
    switch (tone) {
    case XIAOTAI_DESK_TONE_TITLE: return rgb565(255, 255, 255);
    case XIAOTAI_DESK_TONE_GOOD: return rgb565(96, 224, 128);
    case XIAOTAI_DESK_TONE_BAD: return rgb565(255, 96, 80);
    case XIAOTAI_DESK_TONE_QUIET: return rgb565(140, 152, 176);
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

/* One text band: where it lies and how its text is drawn. */
typedef struct {
    uint16_t top, height, text_top;
    uint8_t scale;
    uint16_t background;
} band_t;

static band_t band_of(const xiaotai_status_panel_t *p, unsigned line)
{
    band_t b;
    if (line == 0) {
        b.top = 0;
        b.height = p->title_height;
        b.scale = (uint8_t)(p->compact ? 1U : p->scale + 1U);
        b.text_top = (uint16_t)((p->title_height - STATUS_PANEL_GLYPH_ROWS * b.scale) / 2U);
        b.background = TITLE_BACKGROUND;
    } else {
        b.top = (uint16_t)(p->body_top + (line - 1U) * p->band_height);
        b.height = p->band_height;
        b.scale = p->scale;
        b.text_top = (uint16_t)(p->compact ? 0U : 2U * p->scale);
        b.background = BACKGROUND;
    }
    return b;
}

/* Draws text from x0 up to (not including) limit on one row of a band. */
static void paint_text(uint16_t *row, const band_t *b, unsigned glyph_row, const char *text, unsigned x0,
                       unsigned limit, uint16_t color)
{
    for (const char *c = text; *c && x0 < limit; ++c, x0 += CELL_COLUMNS * b->scale) {
        const uint8_t bits = glyph(*c)[glyph_row];
        if (!bits) continue;
        for (unsigned gx = 0; gx < STATUS_PANEL_GLYPH_COLUMNS; ++gx) {
            if (!(bits & (0x10u >> gx))) continue;
            for (unsigned s = 0; s < b->scale; ++s) {
                const unsigned x = x0 + gx * b->scale + s;
                if (x < limit) row[x] = color;
            }
        }
    }
}

/* Left edge of the title's button, the width when there is none. */
static uint16_t button_left(const xiaotai_status_panel_t *p, const char *label)
{
    const size_t n = strlen(label);
    if (!n) return p->config.width;
    const unsigned scale = p->compact ? 1U : p->scale + 1U;
    const unsigned w = (unsigned)(n + 2U) * CELL_COLUMNS * scale;
    return w >= p->config.width ? 0U : (uint16_t)(p->config.width - w);
}

/* Fills one screen row of a band. */
static void paint_row(const xiaotai_status_panel_t *p, uint16_t *row, const band_t *b, unsigned y_in_band,
                      const xiaotai_desk_status_line_t *line, bool title)
{
    const uint16_t width = p->config.width;
    const uint16_t left = title ? button_left(p, p->button) : width;
    for (uint16_t x = 0; x < width; ++x) row[x] = x < left ? b->background : BUTTON_BACKGROUND;
    if (y_in_band < b->text_top) return;
    const unsigned glyph_row = (y_in_band - b->text_top) / b->scale;
    if (glyph_row >= STATUS_PANEL_GLYPH_ROWS) return;
    paint_text(row, b, glyph_row, line->text, p->compact ? 1U : 4U * p->scale, left, ink(line->tone));
    if (left < width)
        paint_text(row, b, glyph_row, p->button, left + CELL_COLUMNS * b->scale, width, ink(XIAOTAI_DESK_TONE_TITLE));
}

/* Paints rows [top, bottom) of the screen from lines, strip by strip. */
static xiaotai_err_t paint(xiaotai_status_panel_t *p, const xiaotai_desk_status_line_t *lines, uint16_t top,
                           uint16_t bottom)
{
    const xiaotai_status_panel_config_t *c = &p->config;
    for (uint16_t y = top; y < bottom;) {
        const uint16_t rows = (uint16_t)(bottom - y < c->strip_rows ? bottom - y : c->strip_rows);
        for (uint16_t r = 0; r < rows; ++r) {
            const uint16_t screen_y = (uint16_t)(y + r);
            uint16_t *row = c->strip + (size_t)r * c->width;
            unsigned line = LINES;
            for (unsigned i = 0; i < LINES; ++i) {
                const band_t b = band_of(p, i);
                if (screen_y >= b.top && screen_y < b.top + b.height) {
                    line = i;
                    break;
                }
            }
            if (line == LINES) {
                for (uint16_t x = 0; x < c->width; ++x) row[x] = BACKGROUND;
            } else {
                const band_t b = band_of(p, line);
                paint_row(p, row, &b, screen_y - b.top, &lines[line], line == 0);
            }
            if (c->swap_bytes)
                for (uint16_t x = 0; x < c->width; ++x) row[x] = (uint16_t)((row[x] >> 8) | (row[x] << 8));
        }
        const xiaotai_status_panel_area_t area = {0, y, c->width, rows};
        ++p->presents;
        const xiaotai_err_t err = c->present(&area, c->strip, c->ctx);
        if (err != XIAOTAI_OK) {
            ++p->failures;
            p->drawn = false;
            return err;
        }
        y = (uint16_t)(y + rows);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_status_panel_init(xiaotai_status_panel_t *panel, const xiaotai_status_panel_config_t *config)
{
    if (!panel || !config || !config->strip || !config->present || !config->width || !config->height ||
        !config->strip_rows)
        return XIAOTAI_ERR_INVALID_ARG;
    memset(panel, 0, sizeof(*panel));
    panel->config = *config;
    /* Largest body scale (2 or 1) whose title and lines fit the screen. */
    for (uint8_t scale = 2; scale >= 1; --scale) {
        const uint16_t title = (uint16_t)(CELL_ROWS * (scale + 1U) + CELL_ROWS * scale);
        const uint16_t top = (uint16_t)(title + 4U * scale);
        const uint16_t band = (uint16_t)(12U * scale);
        const bool wide = config->width >= 40U * CELL_COLUMNS * scale || scale == 1;
        if (wide && top + (LINES - 1U) * band <= config->height) {
            panel->scale = scale;
            panel->title_height = title;
            panel->body_top = top;
            panel->band_height = band;
            return XIAOTAI_OK;
        }
    }
    /* Compact, for a small screen (a 128x64 OLED): the title as tall as one
     * cell, every other line exactly one glyph tall, a one-pixel margin. */
    if (CELL_ROWS + (LINES - 1U) * STATUS_PANEL_GLYPH_ROWS <= config->height &&
        config->width >= 1U + CELL_COLUMNS * 10U) {
        panel->scale = 1;
        panel->compact = true;
        panel->title_height = CELL_ROWS;
        panel->body_top = CELL_ROWS;
        panel->band_height = STATUS_PANEL_GLYPH_ROWS;
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_INVALID_ARG;
}

void xiaotai_status_panel_set_button(xiaotai_status_panel_t *panel, const char *label)
{
    if (!panel) return;
    size_t n = 0;
    for (; label && label[n] && n + 1U < sizeof panel->button; ++n) panel->button[n] = label[n];
    panel->button[n] = '\0';
}

bool xiaotai_status_panel_button_hit(const xiaotai_status_panel_t *panel, uint16_t x, uint16_t y)
{
    if (!panel || !panel->scale || !panel->shown_button[0]) return false;
    return y < panel->title_height && x >= button_left(panel, panel->shown_button) && x < panel->config.width;
}

void xiaotai_status_panel_invalidate(xiaotai_status_panel_t *panel)
{
    if (panel) panel->drawn = false;
}

xiaotai_err_t xiaotai_status_panel_draw(xiaotai_status_panel_t *panel, const xiaotai_desk_status_t *status,
                                        unsigned *painted)
{
    if (painted) *painted = 0;
    if (!panel || !panel->scale) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_desk_status_line_t lines[LINES];
    xiaotai_desk_status_lines(status, lines);
    unsigned count = 0;
    xiaotai_err_t err = XIAOTAI_OK;
    if (!panel->drawn) {
        err = paint(panel, lines, 0, panel->config.height);
        if (err == XIAOTAI_OK) count = LINES;
    } else {
        const bool button_changed = strcmp(panel->button, panel->shown_button) != 0;
        for (unsigned i = 0; i < LINES && err == XIAOTAI_OK; ++i) {
            if (!strcmp(lines[i].text, panel->shown[i].text) && lines[i].tone == panel->shown[i].tone &&
                !(i == 0 && button_changed))
                continue;
            const band_t b = band_of(panel, i);
            err = paint(panel, lines, b.top, (uint16_t)(b.top + b.height));
            if (err == XIAOTAI_OK) {
                panel->shown[i] = lines[i];
                ++count;
            }
        }
    }
    if (err != XIAOTAI_OK) return err;
    memcpy(panel->shown, lines, sizeof lines);
    memcpy(panel->shown_button, panel->button, sizeof panel->button);
    panel->drawn = true;
    panel->bands += count;
    if (count) ++panel->draws;
    if (painted) *painted = count;
    return XIAOTAI_OK;
}
