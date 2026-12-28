// SPDX-License-Identifier: MIT
#include "xiaotai/status_panel.h"

#include <string.h>

#include "status_panel_font.h"

#define LINES XIAOTAI_DESK_STATUS_LINES
#define CELL_COLUMNS (STATUS_PANEL_GLYPH_COLUMNS + 1U) /* one column apart */
#define CELL_ROWS (STATUS_PANEL_GLYPH_ROWS + 1U)

/* The transport still takes 16-bit pixels. Both monochrome values are
 * invariant under byte swapping. */
static void paint_row(const xiaotai_desk_status_line_t *lines, uint16_t y, uint16_t *row, unsigned width)
{
    memset(row, 0, width * sizeof *row);
    if (y == STATUS_PANEL_GLYPH_ROWS) return;
    const unsigned line = y < CELL_ROWS ? 0U : 1U + (y - CELL_ROWS) / STATUS_PANEL_GLYPH_ROWS;
    if (line >= LINES) return;
    const unsigned r = y < CELL_ROWS ? y : (y - CELL_ROWS) % STATUS_PANEL_GLYPH_ROWS;
    status_panel_font_row(row + 1, width - 1U, lines[line].text, r);
}

/* Paints rows [top, bottom) of the screen from lines, strip by strip. */
static xiaotai_err_t paint(xiaotai_status_panel_t *p, const xiaotai_desk_status_line_t *lines, uint16_t top,
                           uint16_t bottom)
{
    const xiaotai_status_panel_config_t *c = &p->config;
    for (uint16_t y = top; y < bottom;) {
        const uint16_t rows = (uint16_t)(bottom - y < c->strip_rows ? bottom - y : c->strip_rows);
        for (uint16_t r = 0; r < rows; ++r) {
            paint_row(lines, (uint16_t)(y + r), c->strip + (size_t)r * c->width, c->width);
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

static xiaotai_err_t validate_config(const xiaotai_status_panel_config_t *config)
{
    if (!config || !config->strip || !config->present || !config->strip_rows) return XIAOTAI_ERR_INVALID_ARG;
    if (config->height < CELL_ROWS + (LINES - 1U) * STATUS_PANEL_GLYPH_ROWS ||
        config->width < 1U + CELL_COLUMNS * 10U) return XIAOTAI_ERR_INVALID_ARG;
    if (config->width > 128U || config->height > 64U) return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_status_panel_init(xiaotai_status_panel_t *panel, const xiaotai_status_panel_config_t *config)
{
    if (!panel) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t err = validate_config(config);
    if (err != XIAOTAI_OK) return err;
    memset(panel, 0, sizeof *panel);
    panel->config = *config;
    panel->scale = 1;
    panel->compact = true;
    panel->title_height = CELL_ROWS;
    panel->body_top = CELL_ROWS;
    panel->band_height = STATUS_PANEL_GLYPH_ROWS;
    return XIAOTAI_OK;
}

void xiaotai_status_panel_set_button(xiaotai_status_panel_t *panel, const char *label)
{
    (void)panel;
    (void)label;
}

bool xiaotai_status_panel_button_hit(const xiaotai_status_panel_t *panel, uint16_t x, uint16_t y)
{
    (void)panel;
    (void)x;
    (void)y;
    return false;
}

void xiaotai_status_panel_invalidate(xiaotai_status_panel_t *panel)
{
    if (panel) panel->drawn = false;
}

xiaotai_err_t xiaotai_status_panel_draw(xiaotai_status_panel_t *panel, const xiaotai_desk_status_t *status,
                                        unsigned *painted)
{
    if (painted) *painted = 0;
    if (!panel || !status || !panel->scale) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = validate_config(&panel->config);
    if (err != XIAOTAI_OK) return err;
    if (!panel->compact) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_desk_status_line_t lines[LINES];
    xiaotai_desk_status_lines(status, lines);
    unsigned count = 0;
    if (!panel->drawn) {
        err = paint(panel, lines, 0, panel->config.height);
        if (err == XIAOTAI_OK) count = LINES;
    } else {
        for (unsigned i = 0; i < LINES && err == XIAOTAI_OK; ++i) {
            if (!strcmp(lines[i].text, panel->shown[i].text) && lines[i].tone == panel->shown[i].tone) continue;
            const uint16_t top = i ? (uint16_t)(panel->body_top + (i - 1U) * panel->band_height) : 0;
            const uint16_t height = i ? panel->band_height : panel->title_height;
            err = paint(panel, lines, top, (uint16_t)(top + height));
            if (err == XIAOTAI_OK) ++count;
        }
    }
    if (err != XIAOTAI_OK) return err;
    memcpy(panel->shown, lines, sizeof lines);
    panel->drawn = true;
    panel->bands += count;
    if (count) ++panel->draws;
    if (painted) *painted = count;
    return XIAOTAI_OK;
}
