// SPDX-License-Identifier: MIT
/* L5 adapter contract tests for xiaotai_display_st7701_create()
 * (hal/drivers/include/xiaotai/drivers/display_st7701.h -> hal/adapters/display_st7701.c),
 * covering full first-frame backlight gate (rejecting partial 2x2 strips),
 * active-low startup safety, wait+cancel double-failure lock without infinite
 * wait, refusal of secondary DMA submission & panel teardown while locked,
 * and recovery once DMA drains. */
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai_mem_host.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_dsi_tok, s_disp_tok, s_job_tok, s_rst_tok, s_bl_gpio_tok, s_pwm_tok;
static struct {
    int dsi_live, disp_live, rst_live, bl_gpio_live, pwm_live;
    int bl_pin_level;
    int job_live;
    unsigned dcs_count, submit_count, wait_count, cancel_count, disp_close_count;
    uint32_t last_ppm;
    uint32_t last_wait_ms;
    xiaotai_err_t disp_open_err;
    xiaotai_err_t submit_err;
    xiaotai_err_t wait_result;
    bool hide_display_cap;
    xiaotai_rect_t last_area;

    /* Fault injection for wait + cancel double-failure lock */
    xiaotai_err_t force_wait_err;
    xiaotai_err_t force_cancel_err;
} g;

static xiaotai_err_t m_dsi_open(uint32_t ep, xiaotai_dsi_t **out)
{
    (void)ep;
    ++g.dsi_live;
    *out = (xiaotai_dsi_t *)&s_dsi_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_dsi_write(xiaotai_dsi_t *b, uint8_t cmd, const uint8_t *p, uint32_t n, uint32_t ms)
{
    (void)b; (void)cmd; (void)p; (void)n; (void)ms;
    ++g.dcs_count;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_dsi_close(xiaotai_dsi_t *b)
{
    assert(b == (xiaotai_dsi_t *)&s_dsi_tok && g.dsi_live > 0 && g.disp_live == 0);
    --g.dsi_live;
    return XIAOTAI_OK;
}

static xiaotai_err_t m_gpio_open(uint32_t pin, uint32_t dir, uint32_t init, uint32_t ms, xiaotai_gpio_t **out)
{
    (void)dir; (void)ms;
    if (pin == 27u) {
        ++g.rst_live;
        *out = (xiaotai_gpio_t *)&s_rst_tok;
    } else {
        ++g.bl_gpio_live;
        g.bl_pin_level = init ? 1 : 0;
        *out = (xiaotai_gpio_t *)&s_bl_gpio_tok;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t m_gpio_write(xiaotai_gpio_t *p, uint32_t lvl, uint32_t ms)
{
    (void)ms;
    if (p == (xiaotai_gpio_t *)&s_bl_gpio_tok) g.bl_pin_level = lvl ? 1 : 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_gpio_read(xiaotai_gpio_t *p, uint32_t *lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t m_gpio_close(xiaotai_gpio_t *p)
{
    if (p == (xiaotai_gpio_t *)&s_rst_tok) {
        assert(g.rst_live > 0);
        --g.rst_live;
    } else {
        assert(p == (xiaotai_gpio_t *)&s_bl_gpio_tok && g.bl_gpio_live > 0);
        --g.bl_gpio_live;
        g.bl_pin_level = -1;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t m_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    (void)pin;
    assert(g.bl_gpio_live == 0);
    g.bl_pin_level = 0;
    g.last_ppm = 0u;
    ++g.pwm_live;
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *ahz, uint32_t *appm)
{
    (void)p;
    g.last_ppm = ppm;
    g.bl_pin_level = (ppm == 0u) ? 0 : (ppm == 1000000u ? 1 : 2);
    *ahz = hz;
    *appm = ppm;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_pwm_close(xiaotai_pwm_t *p)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && g.pwm_live > 0);
    --g.pwm_live;
    /* Mirror chip-interface.md:105 / pins_idf.c bus_wave_stop(): drives LOW. */
    g.bl_pin_level = 0;
    return XIAOTAI_OK;
}

static xiaotai_err_t m_disp_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out, uint32_t *align)
{
    assert(cfg && cfg->struct_size >= sizeof(*cfg) && cfg->format == XIAOTAI_FORMAT_RGB565LE);
    assert(g.dsi_live == 1); /* DSI control must be opened before display stream */
    if (g.disp_open_err != XIAOTAI_OK) return g.disp_open_err;
    ++g.disp_live;
    *align = 4u;
    *out = (xiaotai_stream_t *)&s_disp_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_submit(xiaotai_stream_t *s, const uint8_t *in, const xiaotai_buffer_t *info,
                                   const uint8_t *ref, uint8_t *out, uint32_t cap, xiaotai_job_t **job)
{
    assert(s == (xiaotai_stream_t *)&s_disp_tok && in && info && !ref && !out && cap == 0 && job);
    assert(info->stride > 0u && info->stride == (uint32_t)info->width * 2u);
    assert(g.job_live == 0); /* Adapter must NEVER submit concurrently while an in-flight job exists */
    ++g.submit_count;
    g.last_area = (xiaotai_rect_t){(uint16_t)info->x, (uint16_t)info->y, (uint16_t)info->width, (uint16_t)info->height};
    if (g.submit_err != XIAOTAI_OK) return g.submit_err;
    g.job_live = 1;
    *job = (xiaotai_job_t *)&s_job_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod)
{
    assert(j == (xiaotai_job_t *)&s_job_tok && g.job_live == 1 && res && prod);
    /* Adapter must NEVER pass UINT32_MAX (infinite wait) on hardware fault. */
    assert(ms != UINT32_MAX);
    g.last_wait_ms = ms;
    ++g.wait_count;
    if (g.force_wait_err != XIAOTAI_OK) return g.force_wait_err;
    g.job_live = 0;
    *res = g.wait_result;
    *prod = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_cancel(xiaotai_job_t *j, uint32_t ms)
{
    assert(j == (xiaotai_job_t *)&s_job_tok && g.job_live == 1);
    assert(ms != UINT32_MAX);
    ++g.cancel_count;
    if (g.force_cancel_err != XIAOTAI_OK) return g.force_cancel_err;
    g.job_live = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_close(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    assert(s == (xiaotai_stream_t *)&s_disp_tok && g.disp_live > 0);
    /* Teardown must NEVER happen while hardware DMA still owns a pixel buffer! */
    assert(g.job_live == 0);
    ++g.disp_close_count;
    --g.disp_live;
    return XIAOTAI_OK;
}

static const xiaotai_chip_cap_t *m_query(uint32_t id)
{
    static const xiaotai_dsi_ops_t dsi_ops = {m_dsi_open, m_dsi_write, m_dsi_close};
    static const xiaotai_gpio_ops_t gpio_ops = {
        .open = m_gpio_open, .read = m_gpio_read, .write = m_gpio_write, .close = m_gpio_close,
    };
    static const xiaotai_pwm_ops_t pwm_ops = {m_pwm_open, m_pwm_set, m_pwm_close};
    static const xiaotai_display_ops_t disp_ops = {
        .open = m_disp_open, .submit = m_disp_submit, .wait = m_disp_wait, .cancel = m_disp_cancel, .close = m_disp_close,
    };
    static const xiaotai_chip_cap_t dsi_cap = {sizeof(dsi_cap), XIAOTAI_CHIP_DSI, 1, 0, 0, 0, 64, sizeof(dsi_ops), &dsi_ops};
    static const xiaotai_chip_cap_t gpio_cap = {sizeof(gpio_cap), XIAOTAI_CHIP_GPIO, 1, 0, 0, 0, 64, sizeof(gpio_ops), &gpio_ops};
    static const xiaotai_chip_cap_t pwm_cap = {sizeof(pwm_cap), XIAOTAI_CHIP_PWM, 1, 0, 0, 0, 40000, sizeof(pwm_ops), &pwm_ops};
    static const xiaotai_chip_cap_t disp_cap = {
        sizeof(disp_cap), XIAOTAI_CHIP_DISPLAY, 1, 0, 0,
        XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION, 480u * 800u * 2u, sizeof(disp_ops), &disp_ops
    };
    switch (id) {
    case XIAOTAI_CHIP_DSI: return &dsi_cap;
    case XIAOTAI_CHIP_GPIO: return &gpio_cap;
    case XIAOTAI_CHIP_PWM: return &pwm_cap;
    case XIAOTAI_CHIP_DISPLAY: return g.hide_display_cap ? NULL : &disp_cap;
    default: return NULL;
    }
}

typedef struct {
    const xiaotai_display_t *disp;
    bool present_before_fail;
    bool set_released;
    xiaotai_err_t present_err;
    int64_t present_elapsed_us;
} bind_ctx_t;

static xiaotai_err_t failing_binder(void *arg, const xiaotai_display_handles_t *handles, bool *released)
{
    bind_ctx_t *ctx = (bind_ctx_t *)arg;
    assert(handles && handles->panel == NULL && handles->touch == NULL && released);
    /* Backlight must remain rejected before open_bound completes. */
    assert(ctx->disp->set_backlight(ctx->disp->self, 50) == XIAOTAI_ERR_INVALID_STATE);
    /* Reentrant open during open_bound must return BUSY. */
    assert(ctx->disp->open(ctx->disp->self, NULL) == XIAOTAI_ERR_BUSY);
    if (ctx->present_before_fail) {
        static const uint16_t px[4] = {1, 2, 3, 4};
        xiaotai_rect_t a = {0, 0, 2, 2};
        int64_t pt0 = xiaotai_time_us();
        ctx->present_err = ctx->disp->present(ctx->disp->self, &a, px);
        ctx->present_elapsed_us = xiaotai_time_us() - pt0;
    }
    *released = ctx->set_released;
    return XIAOTAI_FAIL;
}

int main(void)
{
    xiaotai_mem_host_clear();
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;

    const xiaotai_display_t *disp = NULL;
    xiaotai_display_st7701_config_t cfg = {
        .query = m_query, .endpoint = 0, .native_width = 480, .native_height = 800, .rotation = 270,
        .reset_pin = 27, .backlight_pin = 26, .backlight_hz = 5000, .backlight_active_low = true,
    };

    /* Validation */
    assert(xiaotai_display_st7701_create(NULL, &disp) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_display_st7701_create(&cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);
    cfg.rotation = 135;
    assert(xiaotai_display_st7701_create(&cfg, &disp) == XIAOTAI_ERR_INVALID_ARG && disp == NULL);
    cfg.rotation = 270;
    g.hide_display_cap = true;
    assert(xiaotai_display_st7701_create(&cfg, &disp) == XIAOTAI_ERR_NOT_SUPPORTED && disp == NULL);
    g.hide_display_cap = false;

    /* Create does zero hardware I/O and zero heap allocation */
    assert(xiaotai_display_st7701_create(&cfg, &disp) == XIAOTAI_OK && disp != NULL);
    assert(xiaotai_mem_host_allocations() == 0);
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.rst_live == 0 && g.bl_gpio_live == 0 && g.pwm_live == 0);

    /* Descriptor: 480x800 rotated 270 deg -> logical 800x480, rotation = 3 quarter turns */
    assert(disp->desc.width == 800 && disp->desc.height == 480 && disp->desc.rotation == 3);
    assert(disp->desc.pixel == XIAOTAI_PIXEL_RGB565 && !disp->desc.touch);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0);

    /* Before open: backlight and present return INVALID_STATE */
    uint16_t pixels[4] = {1, 2, 3, 4};
    xiaotai_rect_t area = {0, 0, 2, 2};
    assert(disp->set_backlight(disp->self, 50) == XIAOTAI_ERR_INVALID_STATE);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_INVALID_STATE);

    /* Failed open (display stream open fails) rolls back ST7701 control completely
     * without ever driving active-low backlight pin LOW. */
    g.disp_open_err = XIAOTAI_ERR_NO_MEM;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_NO_MEM);
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.rst_live == 0 && g.bl_gpio_live == 0 && g.pwm_live == 0);
    assert(g.bl_pin_level != 0);
    g.disp_open_err = XIAOTAI_OK;

    /* Successful open holds active-low backlight HIGH (OFF) via GPIO before first frame */
    xiaotai_display_handles_t handles;
    memset(&handles, 0xA5, sizeof(handles));
    assert(disp->open(disp->self, &handles) == XIAOTAI_OK);
    assert(g.dsi_live == 1 && g.disp_live == 1 && g.rst_live == 1 && g.bl_gpio_live == 1 && g.pwm_live == 0);
    assert(g.bl_pin_level == 1 && handles.panel == NULL && handles.touch == NULL);

    /* Idempotent second open */
    unsigned dcs_before = g.dcs_count;
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK && g.dcs_count == dcs_before);

    /* Strict contiguous first-frame gate from (0, 0):
     * 1. set_backlight(70) before full first frame defers lighting
     * 2. standalone bottom-right 2x2 patch {478, 798, 2, 2} MUST NOT light backlight
     * 3. standalone top-left 2x2 {0, 0, 2, 2} and bottom-left 2x2 {0, 798, 2, 2} MUST NOT light
     * 4. standalone bottom band {0, 798, 480, 2} without starting at y==0 MUST NOT light
     * 5. gapped top {0, 0, 480, 400} + bottom {0, 700, 480, 100} (missing 400..699) MUST NOT light
     * 6. contiguous bands covering 0..400, 400..700, 700..800 finally unlock backlight to 70%! */
    assert(disp->set_backlight(disp->self, 70) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t bottom_right_2x2 = {478, 798, 2, 2};
    assert(disp->present(disp->self, &bottom_right_2x2, pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.last_area.width == 2 && g.last_area.height == 2);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t bottom_corner = {0, 798, 2, 2};
    assert(disp->present(disp->self, &bottom_corner, pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    static uint16_t full_pixels[480 * 800];
    xiaotai_rect_t bottom_band = {0, 798, 480, 2};
    assert(disp->present(disp->self, &bottom_band, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t band_top = {0, 0, 480, 400};
    assert(disp->present(disp->self, &band_top, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t band_bot = {0, 700, 480, 100};
    assert(disp->present(disp->self, &band_bot, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t band_mid = {0, 400, 480, 300};
    assert(disp->present(disp->self, &band_mid, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    assert(disp->present(disp->self, &band_bot, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 1 && g.bl_gpio_live == 0 && g.last_ppm == 300000u); /* 70% active-low */

    /* Out-of-native-bounds rejected (481 > native_width 480) */
    xiaotai_rect_t oob = {479, 0, 2, 2};
    assert(disp->present(disp->self, &oob, pixels) == XIAOTAI_ERR_INVALID_ARG);
    assert(disp->present(disp->self, NULL, pixels) == XIAOTAI_ERR_INVALID_ARG);

    /* Backlight control after first frame */
    assert(disp->set_backlight(disp->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    assert(disp->set_backlight(disp->self, 60) == XIAOTAI_OK && g.last_ppm == 400000u);
    assert(disp->set_backlight(disp->self, 0) == XIAOTAI_OK && g.last_ppm == 1000000u);
    assert(disp->set_backlight(disp->self, 100) == XIAOTAI_OK && g.last_ppm == 0u);
    assert(xiaotai_mem_host_allocations() == 0);

    /* Double-failure lock 1 (wait TIMEOUT + cancel TIMEOUT):
     * Must return error immediately without infinite wait, lock state, reject
     * subsequent present() and open() with BUSY (no secondary submit), and
     * recover cleanly once DMA finally drains. */
    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    unsigned submits_before = g.submit_count;
    int64_t t0 = xiaotai_time_us();
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 200000); /* bounded, never hangs */
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);

    /* Locked state rejects new present() non-blockingly without calling submit() */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits_before + 1u && g.last_wait_ms == 0u && g.job_live == 1);
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_BUSY);

    /* Once stream finishes draining, next present reclaims old job and submits new frame */
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.submit_count == submits_before + 2u && g.job_live == 0);

    /* Double-failure lock 2 (wait FAIL + cancel FAIL) */
    g.force_wait_err = XIAOTAI_FAIL;
    g.force_cancel_err = XIAOTAI_FAIL;
    submits_before = g.submit_count;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_FAIL);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK && g.job_live == 0);

    /* Single full-screen first-frame flush (0,0,480,800) immediately unlocks backlight */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    const xiaotai_display_t *disp_full = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &disp_full) == XIAOTAI_OK && disp_full != NULL);
    assert(disp_full->open(disp_full->self, NULL) == XIAOTAI_OK);
    assert(disp_full->set_backlight(disp_full->self, 50) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    /* Bottom-right 2x2 alone still does not unlock */
    assert(disp_full->present(disp_full->self, &bottom_right_2x2, pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    /* Single full-screen present unlocks backlight to 50% (500000 ppm) */
    xiaotai_rect_t full_rect = {0, 0, 480, 800};
    assert(disp_full->present(disp_full->self, &full_rect, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 1 && g.bl_gpio_live == 0 && g.last_ppm == 500000u);

    /* Double-failure teardown refusal via open_bound():
     * First verify clean rollback when no DMA job is locked, then verify that
     * wait+cancel double failure inside open_bound() REFUSES to close/delete
     * stream or panel even when binder sets released=true! */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    const xiaotai_display_t *disp2 = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &disp2) == XIAOTAI_OK && disp2 != NULL);

    bind_ctx_t bctx = {.disp = disp2, .present_before_fail = false, .set_released = true};
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(g.disp_close_count == 1u && g.disp_live == 0 && g.dsi_live == 0 && g.job_live == 0);

    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    bctx = (bind_ctx_t){.disp = disp2, .present_before_fail = true, .set_released = true};
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(bctx.present_err == XIAOTAI_ERR_TIMEOUT && bctx.present_elapsed_us < 100000);
    /* Panel and stream MUST NOT be released while DMA is still locked! */
    assert(g.disp_close_count == 1u && g.disp_live == 1 && g.dsi_live == 1 && g.job_live == 1);
    assert(disp2->open(disp2->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_ERR_BUSY);

    /* Reverse-direction contiguous rotated strips (270 deg right-to-left vertical bands
     * and 180 deg bottom-to-top horizontal bands) unlock first-frame backlight gate while
     * still rejecting gapped strips. */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    const xiaotai_display_t *disp_rtl = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &disp_rtl) == XIAOTAI_OK && disp_rtl != NULL);
    assert(disp_rtl->open(disp_rtl->self, NULL) == XIAOTAI_OK);
    assert(disp_rtl->set_backlight(disp_rtl->self, 80) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    /* Right-to-left vertical bands with a gap must stay locked. */
    xiaotai_rect_t v_right = {320, 0, 160, 800};
    xiaotai_rect_t v_left = {0, 0, 160, 800};
    xiaotai_rect_t v_mid = {160, 0, 160, 800};
    assert(disp_rtl->present(disp_rtl->self, &v_right, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    assert(disp_rtl->present(disp_rtl->self, &v_left, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    assert(disp_rtl->present(disp_rtl->self, &v_mid, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);
    /* Completing contiguous right-to-left sweep from 480 down to 0 unlocks backlight to 80%. */
    assert(disp_rtl->present(disp_rtl->self, &v_left, full_pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 1 && g.bl_gpio_live == 0 && g.last_ppm == 200000u);

    puts("hal_display_st7701: ok");
    return 0;
}
