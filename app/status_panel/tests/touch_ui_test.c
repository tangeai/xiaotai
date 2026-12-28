// SPDX-License-Identifier: MIT
/* The touch UI on a 480x320 memory screen: the first draw covers every row,
 * an unchanged view paints nothing, tabs, buttons and the overlay answer
 * where they are drawn, disabled buttons and empty slots never do, the
 * overlay takes every touch while it is shown; Chinese text is drawn from
 * the 16x16 glyphs and counted, a character without one is counted as
 * missing, text breaks at whole characters, and the frame read back for
 * checks is the frame on the screen. With XIAOTAI_UI_PPM set the Chinese
 * page is also written there as a PPM picture to look at. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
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
    v.buttons[2] = (xiaotai_ui_button_t){.label = "STOP", .action = XIAOTAI_UI_USER + 1, .disabled = true};
    bool painted = false;
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && painted);
    for (unsigned y = 0; y < H; ++y) assert(s_covered[y] == 1);
    assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && !painted && ui.draws == 1);

    /* Three labelled tabs across the bottom, a third of the width each. */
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
    assert(ui.cjk_shown == 0 && ui.missing_shown == 0);

    /* A fourth labelled tab splits the bar in quarters; three keep thirds. */
    {
        xiaotai_ui_view_t four = v;
        four.overlay = false;
        strcpy(four.tabs[3], "SET");
        assert(xiaotai_ui_draw(&ui, &four, &painted) == XIAOTAI_OK && painted);
        assert(xiaotai_ui_hit(&ui, W / 8U, tab_y) == XIAOTAI_UI_TAB0);
        assert(xiaotai_ui_hit(&ui, 3U * W / 8U, tab_y) == XIAOTAI_UI_TAB0 + 1);
        assert(xiaotai_ui_hit(&ui, 5U * W / 8U, tab_y) == XIAOTAI_UI_TAB0 + 2);
        assert(xiaotai_ui_hit(&ui, 7U * W / 8U, tab_y) == XIAOTAI_UI_TAB0 + 3);
        assert(xiaotai_ui_draw(&ui, &v, &painted) == XIAOTAI_OK && painted);
        if (!v.overlay) assert(xiaotai_ui_hit(&ui, W - 20U, tab_y) == XIAOTAI_UI_TAB0 + 2);
    }

    /* Chinese: every character from a glyph, none missing. */
    assert(xiaotai_ui_has_cjk());
    xiaotai_ui_view_t c = {.title = "小钛 3.0  在线", .tab = 0};
    strcpy(c.tabs[0], "AI 对话");
    strcpy(c.tabs[1], "联系人");
    strcpy(c.tabs[2], "对讲");
    strcpy(c.lines[0].text, "AI：对话中  情绪：开心");
    strcpy(c.lines[1].text, "你好呀，1 加 1 等于 2。");
    c.buttons[0] = (xiaotai_ui_button_t){.action = XIAOTAI_UI_USER, .disabled = true};
    c.buttons[1] = (xiaotai_ui_button_t){.label = "结束对话", .action = XIAOTAI_UI_USER + 1};
    assert(xiaotai_ui_draw(&ui, &c, &painted) == XIAOTAI_OK && painted);
    assert(xiaotai_ui_hit(&ui, W / 4U, row_y) == XIAOTAI_UI_NONE);
    assert(xiaotai_ui_hit(&ui, 3U * W / 4U, row_y) == XIAOTAI_UI_USER + 1);
    /* 4 (title), 2 + 3 + 2 (tabs), 1 + 3 + 2 + 1 + 2 (line 0), 3 + 1 + 1 + 2 + 1 (line 1), 4 (button) */
    assert(ui.cjk_shown == 4U + 7U + 9U + 8U + 4U && ui.missing_shown == 0);
    unsigned lit = 0;
    const unsigned band = ui.lines.y + ui.line_height;
    for (unsigned y = band; y < band + ui.line_height; ++y)
        for (unsigned x = 0; x < W; ++x) lit += s_screen[y][x] != s_screen[band][W - 1U];
    assert(lit > 300U); /* the sentence is on the screen */
    /* The frame read back is the frame on the screen. */
    uint16_t row[W];
    for (uint16_t y = 0; y < H; ++y) assert(xiaotai_ui_frame_row(&ui, y, row) && !memcmp(row, s_screen[y], sizeof row));
    assert(!xiaotai_ui_frame_row(&ui, H, row));
    const char *ppm = getenv("XIAOTAI_UI_PPM");
    if (ppm && ppm[0]) {
        FILE *f = fopen(ppm, "wb");
        assert(f);
        fprintf(f, "P6\n%u %u\n255\n", W, H);
        for (unsigned y = 0; y < H; ++y)
            for (unsigned x = 0; x < W; ++x) {
                const uint16_t p = s_screen[y][x];
                const unsigned char rgb[3] = {(unsigned char)((p >> 11) << 3), (unsigned char)(((p >> 5) & 63U) << 2),
                                              (unsigned char)((p & 31U) << 3)};
                fwrite(rgb, 1, 3, f);
            }
        fclose(f);
    }
    /* A character beyond the glyphs is drawn as '?' and counted. */
    strcpy(c.lines[2].text, "\xf0\x9f\x98\x80 \xe2\x82\xac");  /* an emoji and the euro sign */
    assert(xiaotai_ui_draw(&ui, &c, &painted) == XIAOTAI_OK && painted && ui.missing_shown == 2);
    assert(ui.missing_drawn == 2 && ui.cjk_drawn == 2U * 32U);
    /* Width and breaking at whole characters: 16 px glyphs, 2 px apart. */
    assert(xiaotai_ui_text_width(&ui, "等于") == 34U && xiaotai_ui_text_width(&ui, "A") == 10U);
    assert(xiaotai_ui_text_fit(&ui, "等于2", 34U) == 6U && xiaotai_ui_text_fit(&ui, "等于2", 33U) == 3U);
    assert(xiaotai_ui_text_fit(&ui, "等于2", 46U) == 7U && xiaotai_ui_text_width(&ui, "") == 0U);
    /* A big line: twice the size, over its own band and the next one. */
    xiaotai_ui_view_t b = {.title = "绑定"};
    strcpy(b.lines[1].text, "123456");
    b.lines[1].big = true;
    strcpy(b.lines[3].text, "等待绑定");
    assert(xiaotai_ui_draw(&ui, &b, &painted) == XIAOTAI_OK && painted && ui.missing_shown == 0);
    unsigned upper = 0, lower = 0, widest = 0;
    for (unsigned y = ui.lines.y + ui.line_height; y < ui.lines.y + 3U * ui.line_height; ++y) {
        const bool low = y >= ui.lines.y + 2U * ui.line_height;
        for (unsigned x = 0; x < W; ++x)
            if (s_screen[y][x] != s_screen[ui.lines.y][W - 1U]) {
                ++*(low ? &lower : &upper);
                if (x > widest) widest = x;
            }
    }
    assert(upper > 100U && lower > 100U);          /* the digits reach into the next band */
    assert(widest > 6U * 12U && widest < W / 2U); /* six digits at twice the width */
    printf("touch_ui: OK (%u draws, %u presents, %u Chinese characters drawn)\n", (unsigned)ui.draws,
           (unsigned)ui.presents, (unsigned)ui.cjk_drawn);
    return 0;
}
