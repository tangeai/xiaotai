// SPDX-License-Identifier: MIT
#pragma once
/* Touch UI: a small page-and-button screen for finger use, drawn with the
 * status panel's 5x7 font on an RGB565 screen through the same strip and
 * present() as the panel (xiaotai/status_panel.h). The product glue fills a
 * view (a title, a few lines of text, a row of buttons, a tab bar of three
 * pages and an optional overlay strip such as an incoming call) and asks
 * which action a touch at (x, y) means; the UI itself knows nothing of calls
 * or AI.
 *
 *   +---------------------------------------------+
 *   | title                                       |  title band
 *   | line 0 .. line N-1                          |  text lines
 *   | [ button ] [ button ] [ button ]            |  action row
 *   | [ tab 0 ]  [ tab 1 ]  [ tab 2 ]             |  tab bar
 *   +---------------------------------------------+
 *   overlay (when shown): a strip across the middle with its text and two
 *   buttons; while it is shown only its buttons answer a touch.
 *
 * Text is UTF-8: ASCII in the 5x7 font (lower case drawn upper), Chinese
 * characters and symbols in 16x16 one-bit glyphs (GB2312's set, from the
 * shared Noto Sans CJK SC font) unless the build leaves them out
 * (XIAOTAI_STATUS_PANEL_CJK off, for small flash); a character without a
 * glyph is drawn as '?' and counted. A draw paints the whole screen when the view changed and nothing when it
 * did not. Plain C11, no allocation; one UI is used by one task. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/status_panel.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_UI_TEXT_MAX 112U  /* UTF-8 bytes of a line, with the terminator */
#define XIAOTAI_UI_LABEL_MAX 24U  /* of a button or a tab */
#define XIAOTAI_UI_LINES 6U
#define XIAOTAI_UI_BUTTONS 4U
#define XIAOTAI_UI_TABS 4U /* at most; the bar splits among those up to the first unlabelled */

/* Actions a touch can mean; the glue's own actions are its button codes. */
enum {
    XIAOTAI_UI_NONE = 0,
    XIAOTAI_UI_TAB0 = 1,          /* + tab index */
    XIAOTAI_UI_OVERLAY_YES = 8,   /* the overlay's first button */
    XIAOTAI_UI_OVERLAY_NO = 9,    /* its second */
    XIAOTAI_UI_USER = 16,         /* buttons carry codes from here */
};

typedef enum {
    XIAOTAI_UI_INK_PLAIN = 0,
    XIAOTAI_UI_INK_GOOD,
    XIAOTAI_UI_INK_BAD,
    XIAOTAI_UI_INK_QUIET,
} xiaotai_ui_ink_t;

typedef struct {
    char text[XIAOTAI_UI_TEXT_MAX];
    uint8_t ink; /* xiaotai_ui_ink_t */
    bool big;    /* drawn twice as large over this line and the next (leave that one empty) */
} xiaotai_ui_line_t;

typedef struct {
    char label[XIAOTAI_UI_LABEL_MAX];
    uint16_t action;  /* XIAOTAI_UI_USER and up; 0: the slot is empty */
    bool primary;     /* the page's main action, drawn in the accent colour */
    bool disabled;    /* drawn dim and never answers */
} xiaotai_ui_button_t;

typedef struct {
    char title[XIAOTAI_UI_TEXT_MAX];
    xiaotai_ui_line_t lines[XIAOTAI_UI_LINES];
    xiaotai_ui_button_t buttons[XIAOTAI_UI_BUTTONS];
    char tabs[XIAOTAI_UI_TABS][XIAOTAI_UI_LABEL_MAX];
    uint8_t tab;                                   /* the page shown */
    bool overlay;
    char overlay_text[XIAOTAI_UI_TEXT_MAX];
    char overlay_yes[XIAOTAI_UI_LABEL_MAX], overlay_no[XIAOTAI_UI_LABEL_MAX];
} xiaotai_ui_view_t;

typedef struct {
    uint16_t x, y, width, height;
} xiaotai_ui_rect_t;

typedef struct {
    xiaotai_status_panel_config_t config;
    uint8_t scale;                     /* text: 5x7 glyphs times scale */
    xiaotai_ui_rect_t title, lines, row, tabbar, overlay;
    uint16_t line_height;
    xiaotai_ui_view_t shown;           /* what the screen shows, valid when drawn */
    bool drawn;
    uint32_t draws, presents, failures;
    /* Characters drawn by the draws: from the Chinese glyphs, and as '?'
     * for want of a glyph; and the same for the screen shown now. */
    uint32_t cjk_drawn, missing_drawn;
    uint16_t cjk_shown, missing_shown;
} xiaotai_ui_t;

/* XIAOTAI_ERR_INVALID_ARG for a missing buffer or present(), or a screen
 * smaller than 240 x 160. */
xiaotai_err_t xiaotai_ui_init(xiaotai_ui_t *ui, const xiaotai_status_panel_config_t *config);
/* Paints view when it differs from what is shown (*painted true). */
xiaotai_err_t xiaotai_ui_draw(xiaotai_ui_t *ui, const xiaotai_ui_view_t *view, bool *painted);
/* The action of a touch at (x, y) on what is shown: a tab, a button's code,
 * an overlay button, or XIAOTAI_UI_NONE. */
uint16_t xiaotai_ui_hit(const xiaotai_ui_t *ui, uint16_t x, uint16_t y);
/* The next draw paints everything. */
void xiaotai_ui_invalidate(xiaotai_ui_t *ui);
/* Pixels text takes on a line; and how many of its bytes, whole characters,
 * fit in width pixels (to break a long sentence over lines). */
unsigned xiaotai_ui_text_width(const xiaotai_ui_t *ui, const char *text);
size_t xiaotai_ui_text_fit(const xiaotai_ui_t *ui, const char *text, unsigned width);
/* The screen row y of what is shown, RGB565 as computed (not byte-swapped),
 * into row (config.width pixels): a read-only look at the frame for checks.
 * False when nothing is drawn or y is off the screen. */
bool xiaotai_ui_frame_row(const xiaotai_ui_t *ui, uint16_t y, uint16_t *row);
/* True when this build carries the Chinese glyphs. */
bool xiaotai_ui_has_cjk(void);

#ifdef __cplusplus
}
#endif
