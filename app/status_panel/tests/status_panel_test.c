// SPDX-License-Identifier: MIT
/* The status panel on a memory screen: the first draw covers every row once,
 * an unchanged status paints nothing, a change repaints only its bands, a
 * failed present() makes the next draw paint everything, glyphs land where
 * the layout puts them and byte swapping is applied. A 128x64 screen gets
 * the compact layout with all nine lines on it. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/status_panel.h"

#define W 128U
#define H 64U
#define STRIP_ROWS 8U

static uint16_t s_screen[H][W];
static uint16_t s_strip[W * STRIP_ROWS];
static unsigned s_rows_covered[H];
static unsigned s_presents;
static unsigned s_width = W;
static int s_fail_at = -1;

static xiaotai_err_t present(const xiaotai_status_panel_area_t *area, const uint16_t *pixels, void *ctx)
{
    assert(ctx == s_screen);
    assert(area->x == 0 && area->width == s_width && area->height >= 1 && area->height <= STRIP_ROWS);
    assert(area->y + area->height <= H && pixels == s_strip);
    if (s_fail_at >= 0 && s_presents == (unsigned)s_fail_at) {
        ++s_presents;
        return XIAOTAI_ERR_TIMEOUT;
    }
    ++s_presents;
    for (unsigned r = 0; r < area->height; ++r) {
        memcpy(s_screen[area->y + r], pixels + (size_t)r * s_width, s_width * sizeof(uint16_t));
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

static void test_config(xiaotai_status_panel_config_t config)
{
    xiaotai_status_panel_t panel = {0};
    const xiaotai_desk_status_t status = sample();
    assert(xiaotai_status_panel_init(NULL, &config) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_init(&panel, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_draw(NULL, &status, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_ERR_INVALID_ARG);

    config.width = 61;
    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    s_width = config.width;
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_OK);
    assert(s_presents == H / STRIP_ROWS);
    reset_counts();

    /* Even an unchanged status must validate the stored configuration. */
    unsigned painted = 99;
    assert(xiaotai_status_panel_draw(&panel, NULL, &painted) == XIAOTAI_ERR_INVALID_ARG && painted == 0);
    panel.compact = false;
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);
    panel.compact = true;
    static const struct {
        uint16_t width, height;
        xiaotai_err_t error;
    } cases[] = {
        {60, 64, XIAOTAI_ERR_INVALID_ARG}, {128, 63, XIAOTAI_ERR_INVALID_ARG},
        {129, 64, XIAOTAI_ERR_NOT_SUPPORTED}, {128, 65, XIAOTAI_ERR_NOT_SUPPORTED},
        {60, 65, XIAOTAI_ERR_INVALID_ARG}, {129, 63, XIAOTAI_ERR_INVALID_ARG},
        {320, 240, XIAOTAI_ERR_NOT_SUPPORTED},
    };
    xiaotai_status_panel_t other;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        panel.config.width = cases[i].width;
        panel.config.height = cases[i].height;
        assert(xiaotai_status_panel_init(&other, &panel.config) == cases[i].error);
        assert(xiaotai_status_panel_draw(&panel, &status, NULL) == cases[i].error);
    }

    panel.config = config;
    panel.config.present = NULL;
    assert(xiaotai_status_panel_init(&other, &panel.config) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_ERR_INVALID_ARG);
    panel.config = config;
    panel.config.strip = NULL;
    assert(xiaotai_status_panel_init(&other, &panel.config) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_ERR_INVALID_ARG);
    panel.config = config;
    panel.config.strip_rows = 0;
    assert(xiaotai_status_panel_init(&other, &panel.config) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_status_panel_draw(&panel, &status, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(!s_presents);
    s_width = W;
}

int main(void)
{
    xiaotai_status_panel_t panel;
    xiaotai_status_panel_config_t config = {.width = W, .height = H, .strip = s_strip, .strip_rows = STRIP_ROWS,
                                            .present = present, .ctx = s_screen};
    test_config(config);
    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    assert(panel.compact && panel.scale == 1 && panel.title_height == 8 && panel.body_top == 8 &&
           panel.band_height == 7);

    /* First draw: every row exactly once, all nine lines. */
    xiaotai_desk_status_t s = sample();
    unsigned painted = 99;
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == XIAOTAI_DESK_STATUS_LINES);
    for (unsigned y = 0; y < H; ++y) assert(s_rows_covered[y] == 1);
    assert(s_presents == H / STRIP_ROWS);

    for (unsigned y = 0; y < H; ++y) {
        unsigned ink = 0;
        for (unsigned x = 0; x < W; ++x) {
            assert(s_screen[y][x] == 0 || s_screen[y][x] == UINT16_MAX);
            ink += s_screen[y][x] != 0;
        }
        if (y == 7U) assert(!ink);
        if (y < 7U || y >= H - 7U) assert(ink);
    }

    /* Same status: nothing painted. */
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 0 && s_presents == 0);

    /* A key press: its line and the update counter, nothing else. */
    ++s.key_presses;
    ++s.revision;
    reset_counts();
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 2);
    for (unsigned y = 0; y < H; ++y) {
        const bool key_band = y >= 8 + 3 * 7 && y < 8 + 4 * 7;
        const bool update_band = y >= 8 + 5 * 7 && y < 8 + 6 * 7;
        assert(s_rows_covered[y] == (key_band || update_band ? 1U : 0U));
    }

    /* The link drops: the changed status is redrawn. */
    s.network_up = false;
    s.network_downs = 1;
    ++s.revision;
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 3);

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

    xiaotai_status_panel_set_button(&panel, "AI TALK");
    assert(!xiaotai_status_panel_button_hit(&panel, W - 2U, 2U));
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK && painted == 0);

    /* Byte swapping: the same screen, every pixel with its bytes exchanged. */
    static uint16_t plain[H][W];
    memcpy(plain, s_screen, sizeof plain);
    config.swap_bytes = true;
    assert(xiaotai_status_panel_init(&panel, &config) == XIAOTAI_OK);
    assert(xiaotai_status_panel_draw(&panel, &s, &painted) == XIAOTAI_OK);
    for (unsigned y = 0; y < H; ++y)
        for (unsigned x = 0; x < W; ++x)
            assert(s_screen[y][x] == (uint16_t)((plain[y][x] >> 8) | (plain[y][x] << 8)));

    printf("status_panel: OK (%u draws, %u bands, %u presents)\n", (unsigned)panel.draws, (unsigned)panel.bands,
           (unsigned)panel.presents);
    return 0;
}
