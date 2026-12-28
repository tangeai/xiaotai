// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#define STATUS_PANEL_FIRST_CHAR 0x20
#define STATUS_PANEL_GLYPHS 64U
#define STATUS_PANEL_GLYPH_COLUMNS 5U
#define STATUS_PANEL_GLYPH_ROWS 7U

extern const uint8_t status_panel_font[STATUS_PANEL_GLYPHS][STATUS_PANEL_GLYPH_ROWS];

const uint8_t *status_panel_font_glyph(uint32_t code);

/* Set the ink pixels of a single 5x7 text row in a pre-cleared strip. */
void status_panel_font_row(uint16_t *row, unsigned width, const char *text, unsigned y);
