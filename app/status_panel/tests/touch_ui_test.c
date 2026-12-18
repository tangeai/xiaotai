// SPDX-License-Identifier: MIT
/* The touch UI on a 480x320 memory screen: the first draw covers every row,
 * an unchanged view paints nothing, tabs, buttons and the overlay answer
 * where they are drawn, disabled buttons and empty slots never do, the
 * overlay takes every touch while it is shown. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/touch_ui.h"

#define W 480U
#define H 320U
#define ROWS 24U

static uint16_t s_screen[H][W];
static uint16_t s_strip[W * ROWS];
static unsigned s_covered[H];

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    assert(area->x == 0 && area->width == W && area->y + area->height <= H);
    for (unsigned r = 0; r < area->height; ++r) {
        memcpy(s_screen[area->y + r], pixels + (size_t)r * W, W * sizeof(uint16_t));
        ++s_covered[area->y + r];
    }
    return XIAOTAI_OK;
}

int main(void)
{
    xiaotai_ui_t ui;
    const xiaotai_status_panel_config_t config = {.width = W, .height = H, .strip = s_strip, .strip_rows = ROWS,
                                                  .present = present};
    xiaotai_status_panel_config_t small = config;
    small.width = 128;
    small.height = 64;
    assert(xiaotai_ui_init(&ui, &small) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_init(&ui, &config) == XIAOTAI_OK && ui.scale == 2);
    assert(xiaotai_ui_hit(&ui, 10, 10) == XIAOTAI_UI_NONE); /* nothing shown yet */

    xiaotai_ui_view_t v = {.title = "XIAOTAI  ONLINE", .tab = 0};
    strcpy(v.tabs[0], "AI");
    strcpy(v.tabs[1], "CALLS");
    strcpy(v.tabs[2], "ROOM");
    strcpy(v.lines[0].text, "AI: IDLE");
    v.buttons[0] = (xiaotai_ui_button_t){.label = "START AI", .action = XIAOTAI_UI_USER, .primary = true};
    v.buttons[2] = (xiaotai_ui_button_t){.label = "DONE", .action = XIAOTAI_UI_USER + 1, .disabled = true};
    bool painted = false;
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && painted);
    for (unsigned y = 0; y < H; ++y) assert(s_covered[y] == 1);
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && !painted && ui.draws == 1);

    /* Tabs across the bottom, a third of the width each. */
    const uint16_t tab_y = (uint16_t)(ui.tabbar.y + ui.tabbar.height / 2U);
    assert(xiaotai_ui_hit(&ui, 20, tab_y) == XIAOTAI_UI_TAB0);
    assert(xiaotai_ui_hit(&ui, W / 2U, tab_y) == XIAOTAI_UI_TAB0 + 1);
    assert(xiaotai_ui_hit(&ui, W - 20U, tab_y) == XIAOTAI_UI_TAB0 + 2);
    /* Two buttons share the row: the first answers, the disabled one does not. */
    const uint16_t row_y = (uint16_t)(ui.row.y + ui.row.height / 2U);
    assert(xiaotai_ui_hit(&ui, W / 4U, row_y) == XIAOTAI_UI_USER);
    assert(xiaotai_ui_hit(&ui, 3U * W / 4U, row_y) == XIAOTAI_UI_NONE);
    assert(s_screen[row_y][W / 4U] != s_screen[row_y][3U * W / 4U]); /* primary vs dim */
    /* The title and the lines are no buttons. */
    assert(xiaotai_ui_hit(&ui, 20, 10) == XIAOTAI_UI_NONE);
    assert(xiaotai_ui_hit(&ui, 20, (uint16_t)(ui.lines.y + 4U)) == XIAOTAI_UI_NONE);

    /* The overlay: drawn on top, the only thing that answers. */
    v.overlay = true;
    strcpy(v.overlay_text, "CALL FROM KITCHEN");
    strcpy(v.overlay_yes, "ANSWER");
    strcpy(v.overlay_no, "REJECT");
    memset(s_covered, 0, sizeof s_covered);
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && painted);
    const uint16_t oy = (uint16_t)(ui.overlay.y + 3U * ui.overlay.height / 4U);
    assert(xiaotai_ui_hit(&ui, (uint16_t)(ui.overlay.x + ui.overlay.width / 4U), oy) == XIAOTAI_UI_OVERLAY_YES);
    assert(xiaotai_ui_hit(&ui, (uint16_t)(ui.overlay.x + 3U * ui.overlay.width / 4U), oy) == XIAOTAI_UI_OVERLAY_NO);
    assert(xiaotai_ui_hit(&ui, 20, tab_y) == XIAOTAI_UI_NONE);
    assert(xiaotai_ui_hit(&ui, W / 4U, row_y) == XIAOTAI_UI_NONE);

    /* invalidate(): the same view is painted again. */
    xiaotai_ui_invalidate(&ui);
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && painted && ui.draws == 3);
    printf("touch_ui: OK (%u draws, %u presents)\n", (unsigned)ui.draws, (unsigned)ui.presents);
    return 0;
}
