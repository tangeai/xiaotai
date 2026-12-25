// SPDX-License-Identifier: MIT
#pragma once
/* Status panel: draws the desk's live status (xiaotai/desk_ui_contract.h) as text
 * lines on an RGB565 screen, a title band and one band per line, with a 5x7
 * bitmap font scaled to the screen. A screen too small for that (a 128x64
 * monochrome OLED, through a part that takes RGB565) gets the compact layout:
 * unscaled glyphs, a one-cell title and every line one glyph tall, so all
 * nine lines fit in 64 rows. No screen library: the panel fills the
 * caller's strip buffer row by row and hands each filled strip to present(),
 * which the product glue connects to its display part (xiaotai/hal.h).
 *
 * The first draw paints the whole screen; later draws repaint only the bands
 * whose line changed, so a key press repaints one band. A failed present()
 * marks the screen as unknown and the next draw paints everything again.
 *
 * Plain C11; one panel is used by one task. */
#include <stdbool.h>
#include <stdint.h>

#include "xiaotai/desk_ui_contract.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t x, y, width, height;
} xiaotai_status_panel_area_t;

/* Longest button label, with its terminator. */
#define XIAOTAI_STATUS_PANEL_BUTTON_MAX 16U

/* Shows width x height pixels, row by row, at area. Returns XIAOTAI_OK once
 * the pixels may be overwritten (the panel reuses the strip right away). */
typedef xiaotai_err_t (*xiaotai_status_panel_present_fn)(const xiaotai_status_panel_area_t *area,
                                                         const uint16_t *pixels, void *ctx);

typedef struct {
    uint16_t width, height;  /* the screen, in pixels */
    uint16_t *strip;         /* width * strip_rows pixels, owned by the caller */
    uint16_t strip_rows;     /* at least 1 */
    bool swap_bytes;         /* RGB565 goes out high byte first */
    xiaotai_status_panel_present_fn present;
    void *ctx;
} xiaotai_status_panel_config_t;

typedef struct {
    xiaotai_status_panel_config_t config;
    /* Layout, from the screen size. */
    uint8_t scale;           /* body text: 5x7 glyphs times scale */
    bool compact;            /* the small-screen layout above */
    uint16_t title_height, body_top, band_height;
    /* What the screen shows; valid when drawn. */
    bool drawn;
    xiaotai_desk_status_line_t shown[XIAOTAI_DESK_STATUS_LINES];
    /* The title's button: what the next draw shows, what the screen shows. */
    char button[XIAOTAI_STATUS_PANEL_BUTTON_MAX];
    char shown_button[XIAOTAI_STATUS_PANEL_BUTTON_MAX];
    /* Counters: draws that painted something, bands painted, present() calls
     * and failures. */
    uint32_t draws, bands, presents, failures;
} xiaotai_status_panel_t;

/* XIAOTAI_ERR_INVALID_ARG for a missing buffer or present(), a zero size or
 * a screen too small even for the compact layout (64 rows, 61 columns). */
xiaotai_err_t xiaotai_status_panel_init(xiaotai_status_panel_t *panel, const xiaotai_status_panel_config_t *config);

/* Paints what differs from what the screen shows (everything the first time).
 * *painted (may be NULL) receives the number of bands painted, 0 when the
 * screen already showed this status. Stops at the first failed present() and
 * returns its error. */
xiaotai_err_t xiaotai_status_panel_draw(xiaotai_status_panel_t *panel, const xiaotai_desk_status_t *status,
                                        unsigned *painted);

/* A button at the right end of the title band (upper-case ASCII; NULL or ""
 * removes it): the next draw repaints the title with it, the title's text
 * stops where it begins. The panel only draws it; whoever reads the touch
 * asks xiaotai_status_panel_button_hit(). */
void xiaotai_status_panel_set_button(xiaotai_status_panel_t *panel, const char *label);
/* True when (x, y), in the screen's frame, lies on the button as drawn. */
bool xiaotai_status_panel_button_hit(const xiaotai_status_panel_t *panel, uint16_t x, uint16_t y);

/* The screen was drawn over by someone else: the next draw paints everything. */
void xiaotai_status_panel_invalidate(xiaotai_status_panel_t *panel);

#ifdef __cplusplus
}
#endif
