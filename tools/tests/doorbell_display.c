// SPDX-License-Identifier: MIT
#include <assert.h>
#include "xiaotai_frame_sink.h"
#include "xiaotai_product_config.h"
#include "xiaotai/hal.h"

/* Reuse the HAL tests' hardware doubles with the production drivers. */
#define main driver_test_main
#ifdef CO5300
#include "hal/drivers/tests/display_co5300_idf_test.c"
#elif defined(ST7701)
#include "hal/tests/display_st7701_test.c"
#include "xiaotai/port/log.h"
static int64_t now;
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_os_host_advance_us(int64_t delta) { if (delta > 0) now += delta; }
void xiaotai_delay_ms(uint32_t ms) { now += ms * 1000; }
bool xiaotai_log_enabled(uint8_t level, const char *tag) { (void)level; (void)tag; return false; }
#endif
#undef main

enum { W = XIAOTAI_SCREEN_WIDTH, H = XIAOTAI_SCREEN_HEIGHT };
static xiaotai_display_t panel;
static const xiaotai_display_t *driver;
static uint16_t logical[H][W];
static unsigned count, opens;
static bool recording;

const char *xiaotai_app_home(void) { return "doorbell"; }
const xiaotai_display_t *xiaotai_hal_display(size_t index) { return index ? NULL : &panel; }
static xiaotai_err_t open_panel(void *self, xiaotai_display_handles_t *handles)
{
    ++opens;
    return XIAOTAI_OK;
}

static xiaotai_err_t capture(void *self, const xiaotai_rect_t *r, const void *data)
{
    if (driver) {
        xiaotai_err_t err = driver->present(self, r, data);
        if (err) return err;
    }
    if (panel.desc.flags & XIAOTAI_DISPLAY_EVEN_ROWS) assert(!((r->y | r->height) & 1));
    if (panel.desc.flags & XIAOTAI_DISPLAY_EVEN_AREAS) assert(!((r->x | r->width) & 1));
    const uint16_t *pixels = data;
    for (unsigned j = 0; j < r->height; ++j) {
        for (unsigned i = 0; i < r->width; ++i) {
            unsigned x = r->x + i, y = r->y + j;
            if (panel.desc.rotation == 1) { unsigned t = x; x = panel.desc.width - 1 - y; y = t; }
            if (panel.desc.rotation == 2) { x = panel.desc.width - 1 - x; y = panel.desc.height - 1 - y; }
            if (panel.desc.rotation == 3) { unsigned t = x; x = y; y = panel.desc.height - 1 - t; }
            assert(x < panel.desc.width && y < panel.desc.height && x < W && y < H);
            uint16_t pixel = *pixels++;
            if (panel.desc.flags & XIAOTAI_DISPLAY_SWAP_BYTES)
                pixel = (uint16_t)((pixel >> 8) | (pixel << 8));
            if (recording) logical[y][x] = pixel;
            else assert(pixel == logical[y][x]);
            ++count;
        }
    }
    return XIAOTAI_OK;
}

int main(void)
{
    panel = (xiaotai_display_t){
        .desc = {.width = W, .height = H, .flags = XIAOTAI_DISPLAY_SWAP_BYTES},
        .open = open_panel, .present = capture,
    };
    recording = true;
    assert(xiaotai_home_start(&xiaotai_frame_sink) == XIAOTAI_OK && count == W * H);
    recording = false;
    count = 0;
#ifdef CO5300
    xiaotai_display_co5300_config_t cfg = square;
    cfg.width = W;
    cfg.height = H;
    cfg.gap_x = GAP;
    cfg.transfer_pixels = TRANSFER;
    cfg.touch_bus = NULL;
    driver = create(&cfg);
#elif defined(ST7701)
    xiaotai_display_st7701_config_t cfg = {
        .query = m_query, .native_width = H, .native_height = W, .rotation = ROTATION,
        .reset_pin = 27, .backlight_pin = 26, .backlight_hz = 5000, .backlight_active_low = true,
    };
    assert(xiaotai_display_st7701_create(&cfg, &driver) == XIAOTAI_OK);
#elif !XIAOTAI_ENABLE_COLOR
    panel.desc.flags = 0;
#endif
    if (driver) {
        panel = *driver;
        panel.present = capture;
    }
    assert(xiaotai_home_start(&xiaotai_frame_sink) == XIAOTAI_OK && count == W * H);
#ifdef ST7701
    assert(g.pwm_live);
#endif
    if (driver) return 0;

    /* Full logical strips become native columns on quarter turns. */
    for (unsigned turn = 1; turn <= 3; ++turn) {
        panel.desc.rotation = turn;
        panel.desc.flags = turn & 1 ? XIAOTAI_DISPLAY_EVEN_AREAS : XIAOTAI_DISPLAY_EVEN_ROWS;
        count = 0;
        assert(xiaotai_home_start(&xiaotai_frame_sink) == XIAOTAI_OK && count == W * H);
        count = 0;
        const unsigned before = opens;
        panel.desc.height = H - 1;
        assert(xiaotai_home_start(&xiaotai_frame_sink) == XIAOTAI_ERR_INVALID_ARG && !count);
        assert(opens == before);
        panel.desc.height = H;
    }
    panel.desc.rotation = 0;
    panel.desc.flags = 0;
    panel.desc.height = H - 1;
    recording = true;
    assert(xiaotai_home_start(&xiaotai_frame_sink) == XIAOTAI_OK && count == W * (H - 1));
}
