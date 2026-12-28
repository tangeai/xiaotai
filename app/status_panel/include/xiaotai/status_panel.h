// SPDX-License-Identifier: MIT
#pragma once
/* T1 monochrome fallback for the desk's live status (xiaotai/desk_ui_contract.h).
 * The view is 61..128 pixels wide and exactly 64 rows high. Unscaled 5x7
 * glyphs fit all nine lines in an eight-row title and eight seven-row bands.
 * The panel fills the caller's strip buffer row by row and passes each strip
 * to present() as 16-bit RGB565, using only black (0x0000) and white (0xffff).
 *
 * The first draw paints the whole screen. Later draws repaint only the bands
 * whose lines changed. A failed present() marks the screen as unknown and
 * the next draw paints everything again.
 *
 * Plain C11. One panel is used by one task. */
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

/* Size of each legacy button field, retained for ABI compatibility. */
#define XIAOTAI_STATUS_PANEL_BUTTON_MAX 16U

/* Shows width x height pixels, row by row, at area. Returns XIAOTAI_OK once
 * the pixels may be overwritten (the panel reuses the strip right away). */
typedef xiaotai_err_t (*xiaotai_status_panel_present_fn)(const xiaotai_status_panel_area_t *area,
                                                         const uint16_t *pixels, void *ctx);

typedef struct {
    uint16_t width, height;  /* the screen, in pixels */
    uint16_t *strip;         /* width * strip_rows pixels, owned by the caller */
    uint16_t strip_rows;     /* at least 1 */
    bool swap_bytes;         /* high byte first, unchanged for black and white */
    xiaotai_status_panel_present_fn present;
    void *ctx;
} xiaotai_status_panel_config_t;

typedef struct {
    xiaotai_status_panel_config_t config;
    /* Fixed T1 layout. */
    uint8_t scale;           /* 1 for unscaled 5x7 glyphs */
    bool compact;            /* true after successful initialization */
    uint16_t title_height, body_top, band_height;
    /* What the screen shows; valid when drawn. */
    bool drawn;
    xiaotai_desk_status_line_t shown[XIAOTAI_DESK_STATUS_LINES];
    /* Deprecated. Both fields remain for ABI compatibility only and are
     * ignored for drawing and hit testing. */
    char button[XIAOTAI_STATUS_PANEL_BUTTON_MAX];
    char shown_button[XIAOTAI_STATUS_PANEL_BUTTON_MAX];
    /* Counters: draws that painted something, bands painted, present() calls
     * and failures. */
    uint32_t draws, bands, presents, failures;
} xiaotai_status_panel_t;

/* Returns XIAOTAI_ERR_INVALID_ARG for a NULL panel, config, strip or present,
 * zero strip_rows, width < 61 or height < 64. Otherwise width > 128 or
 * height > 64 returns XIAOTAI_ERR_NOT_SUPPORTED. */
xiaotai_err_t xiaotai_status_panel_init(xiaotai_status_panel_t *panel, const xiaotai_status_panel_config_t *config);

/* Returns XIAOTAI_ERR_INVALID_ARG for a NULL panel or status, an uninitialized
 * panel, width < 61 or height < 64. Otherwise width > 128, height > 64 or
 * !panel->compact returns XIAOTAI_ERR_NOT_SUPPORTED.
 * Paints what differs from what the screen shows (everything the first time).
 * *painted (may be NULL) receives the number of bands painted, 0 when the
 * screen already showed this status. Stops at the first failed present() and
 * returns its error. */
xiaotai_err_t xiaotai_status_panel_draw(xiaotai_status_panel_t *panel, const xiaotai_desk_status_t *status,
                                        unsigned *painted);

/* Deprecated compatibility no-op. Silently ignores the label, draws no
 * title button and leaves visible button state unchanged. */
void xiaotai_status_panel_set_button(xiaotai_status_panel_t *panel, const char *label);
/* Deprecated compatibility entry point. Always returns false. */
bool xiaotai_status_panel_button_hit(const xiaotai_status_panel_t *panel, uint16_t x, uint16_t y);

/* The screen was drawn over by someone else: the next draw paints everything. */
void xiaotai_status_panel_invalidate(xiaotai_status_panel_t *panel);

#ifdef __cplusplus
}
#endif
