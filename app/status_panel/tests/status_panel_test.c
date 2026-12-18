// SPDX-License-Identifier: MIT
/* The status panel on a memory screen: the first draw covers every row once,
 * an unchanged status paints nothing, a change repaints only its bands, a
 * failed present() makes the next draw paint everything, glyphs land where
 * the layout puts them and byte swapping is applied. A 128x64 screen gets
 * the compact layout with all nine lines on it. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/status_panel.h"

#define W 480U
#define H 320U
#define STRIP_ROWS 40U

static uint16_t s_screen[H][W];
static uint16_t s_strip[W * STRIP_ROWS];
static unsigned s_rows_covered[H];
static unsigned s_presents;
static int s_fail_at = -1;

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    assert(ctx == s_screen);
    assert(area->x == 0 && area->width == W && area->height >= 1 && area->height <= STRIP_ROWS);
    assert(area->y + area->height <= H && pixels == s_strip);
    if (s_fail_at >= 0 && s_presents == (unsigned)s_fail_at) {
        ++s_presents;
        return XIAOTAI_ERR_TIMEOUT;
    }
    ++s_presents;
    for (unsigned r = 0; r < area->height; ++r) {
        memcpy(s_screen[area->y + r], pixels + (size_t)r * W, W * sizeof(uint16_t));
        ++s_rows_covered[area->y + r];
    }
    return XIAOTAI_OK;
}

static void reset_counts(void)
{
    memset(s_rows_covered, 0, sizeof s_rows_covered);
    s_presents = 0;
}

static xiaotai_desk_status_t sample(void)
{
    xiaotai_desk_status_t s;
    memset(&s, 0, sizeof s);
    s.revision = 5;
    snprintf(s.board, sizeof s.board, "TEST BOARD");
    s.parts[XIAOTAI_DESK_DISPLAY] = s.parts[XIAOTAI_DESK_AUDIO] = s.parts[XIAOTAI_DESK_CAMERA] = XIAOTAI_DESK_PART_READY;
    s.parts[XIAOTAI_DESK_KEY] = s.parts[XIAOTAI_DESK_TOUCH] = XIAOTAI_DESK_PART_READY;
    s.network_known = s.network_up = true;
    s.network_generation = 1;
    s.network_ups = 1;
    s.touch_x = s.touch_y = -1;
    return s;
}

#define SW 128U
#define SH 64U
static uint16_t s_small[SH][SW];
static unsigned s_small_rows[SH];

static xiaotai_err_t present_small(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    (void)ctx;
    assert(area->x == 0 && area->width == SW && area->y + area->height <= SH);
    for (unsigned r = 0; r < area->height; ++r) {
        memcpy(s_small[area->y + r], pixels + (size_t)r * SW, SW * sizeof(uint16_t));
        ++s_small_rows[area->y + r];
    }
    return XIAOTAI_OK;
}

/* Rows of the small screen with any pixel unlike the band's first pixel. */
static unsigned inked_rows(unsigned top, unsigned bottom)
{
    unsigned rows = 0;
    for (unsigned y = top; y < bottom; ++y) {
        for (unsigned x = 1; x < SW; ++x) {
            if (s_small[y][x] != s_small[y][0]) {
                ++rows;
                break;
            }
        }
    }
    return rows;
}

static void compact_layout(const xiaotai_desk_status_t *status)
{
    static uint16_t strip[SW * 8U];
    xiaotai_status_panel_t panel;
    const xiaotai_status_panel_config_t config = {.width = SW, .height = SH, .strip = strip, .strip_rows = 8,
                                                  .present = present_small};
    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    assert(panel.compact && panel.scale == 1 && panel.title_height == 8 && panel.body_top == 8 &&
           panel.band_height == 7);
    unsigned painted = 0;
    assert(xiaotai_status_panel_draw(&panel, status, &painted) == XIAOTAI_OK && painted == XIAOTAI_DESK_STATUS_LINES);
    for (unsigned y = 0; y < SH; ++y) assert(s_small_rows[y] == 1);
    /* The title's glyphs fill its first seven rows; the last line ends on the
     * screen's last row. */
    assert(inked_rows(0, 7) > 0 && inked_rows(7, 8) == 0);
    assert(8U + 8U * 7U == SH && inked_rows(SH - 7U, SH) > 0);
    /* Smaller than that: refused. */
    xiaotai_status_panel_config_t bad = config;
    bad.height = 63;
    assert(xiaotai_status_panel_init(&panel, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = config;
    bad.width = 60;
    assert(xiaotai_status_panel_init(&panel, &bad) == XIAOTAI_ERR_INVALID_ARG);
}

int main(void)
{
    xiaotai_status_panel_t panel;
    xiaotai_status_panel_config_t config = {.width = W, .height = H, .strip = s_strip, .strip_rows = STRIP_ROWS,
                                            .present = present, .ctx = s_screen};
    /* Refused set-ups. */
    xiaotai_status_panel_config_t bad = config;
    bad.present = NULL;
    assert(xiaotai_status_panel_init(&panel, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = config;
    bad.width = 100;
    bad.height = 50;
    assert(xiaotai_status_panel_init(&panel, &bad) == XIAOTAI_ERR_INVALID_ARG);
    bad = config;
    bad.width = 240;
    bad.height = 135;
    assert(xiaotai_status_panel_init(&panel, &bad) == XIAOTAI_OK && panel.scale == 1 && !panel.compact);

    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    assert(panel.scale == 2 && panel.title_height == 40 && panel.body_top == 48 && panel.band_height == 24);

    /* First draw: every row exactly once, all seven lines. */
    xiaotai_desk_status_t s = sample();
    unsigned painted = 99;
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == XIAOTAI_DESK_STATUS_LINES);
    for (unsigned y = 0; y < H; ++y) assert(s_rows_covered[y] == 1);
    assert(s_presents == H / STRIP_ROWS);

    /* Layout: title background at the top, body background below the lines,
     * the first pixel of the 'W' of "WI-FI" (line 1, scale 2) in the good
     * colour at x 8, y 48 + 4. */
    const uint16_t title_bg = s_screen[0][0];
    const uint16_t body_bg = s_screen[H - 1][W - 1];
    assert(title_bg != body_bg);
    assert(s_screen[52][8] != body_bg && s_screen[52][9] == s_screen[52][8]);
    assert(s_screen[52][7] == body_bg);
    const uint16_t good = s_screen[52][8];

    /* Same status: nothing painted. */
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 0 && s_presents == 0);

    /* A key press: its line and the update counter, nothing else. */
    ++s.key_presses;
    ++s.revision;
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 2);
    for (unsigned y = 0; y < H; ++y) {
        const bool key_band = y >= 48 + 3 * 24 && y < 48 + 4 * 24;
        const bool update_band = y >= 48 + 5 * 24 && y < 48 + 6 * 24;
        assert(s_rows_covered[y] == (key_band || update_band ? 1U : 0U));
    }

    /* The link drops: line 1 turns to the bad colour. */
    s.network_up = false;
    s.network_downs = 1;
    ++s.revision;
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 3);
    assert(s_screen[52][8] != good && s_screen[52][8] != body_bg);

    /* A failed present(): the error comes back and the next draw is full. */
    ++s.touches;
    s.touch_x = 10;
    s.touch_y = 20;
    ++s.revision;
    reset_counts();
    s_fail_at = 0;
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_ERR_TIMEOUT && painted == 0);
    assert(panel.failures == 1);
    s_fail_at = -1;
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == XIAOTAI_DESK_STATUS_LINES);
    for (unsigned y = 0; y < H; ++y) assert(s_rows_covered[y] == 1);

    /* invalidate(): full again. */
    xiaotai_status_panel_invalidate(&panel);
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == XIAOTAI_DESK_STATUS_LINES);

    /* The title's button: drawn at the right end of the title band only, a
     * change repaints the title alone, the hit test follows what is shown. */
    assert(!xiaotai_status_panel_button_hit(&panel, W - 2U, 2U));
    xiaotai_status_panel_set_button(&panel, "AI TALK");
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 1);
    for (unsigned y = 0; y < H; ++y) assert(s_rows_covered[y] == (y < panel.title_height ? 1U : 0U));
    const uint16_t button_color = s_screen[1][W - 2U];
    assert(button_color != s_screen[1][2] && s_screen[1][W / 2U] == s_screen[1][2]);
    assert(xiaotai_status_panel_button_hit(&panel, W - 2U, 2U));
    assert(!xiaotai_status_panel_button_hit(&panel, W - 2U, panel.title_height));
    assert(!xiaotai_status_panel_button_hit(&panel, 2U, 2U));
    /* The same label again: nothing to paint. */
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 0);
    xiaotai_status_panel_set_button(&panel, "HANG UP AND MORE THAN FITS");
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 1);
    assert(strlen(panel.shown_button) == XIAOTAI_STATUS_PANEL_BUTTON_MAX - 1U);
    xiaotai_status_panel_set_button(&panel, NULL);
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 1);
    assert(!xiaotai_status_panel_button_hit(&panel, W - 2U, 2U) && s_screen[1][W - 2U] == s_screen[1][2]);

    /* Byte swapping: the same screen, every pixel with its bytes exchanged. */
    static uint16_t plain[H][W];
    memcpy(plain, s_screen, sizeof plain);
    config.swap_bytes = true;
    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK);
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x)
            assert(s_screen[y][x] == (uint16_t)((plain[y][x] >> 8) | (plain[y][x] << 8)));

    compact_layout(&s);

    printf("status_panel: OK (%u draws, %u bands, %u presents)\n", (unsigned)panel.draws, (unsigned)panel.bands,
           (unsigned)panel.presents);
    return 0;
}
