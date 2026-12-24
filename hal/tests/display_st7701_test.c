// SPDX-License-Identifier: MIT
/* L5 adapter contract tests for xiaotai_display_st7701_create()
 * (hal/drivers/include/xiaotai/drivers/display_st7701.h -> hal/adapters/display_st7701.c),
 * including first-frame backlight gate deferral, active-low startup safety,
 * delayed DMA callback pixel-borrow safety under ASan, and in-flight job
 * retention when cancel() fails. */
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai_mem_host.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_dsi_tok, s_disp_tok, s_job_tok, s_rst_tok, s_bl_gpio_tok, s_pwm_tok;
static struct {
    int dsi_live, disp_live, rst_live, bl_gpio_live, pwm_live;
    int bl_pin_level;
    int job_live;
    unsigned dcs_count, submit_count, wait_count, cancel_count;
    uint32_t last_ppm;
    xiaotai_err_t disp_open_err;
    xiaotai_err_t submit_err;
    xiaotai_err_t wait_result;
    bool hide_display_cap;
    xiaotai_rect_t last_area;

    /* P0 delayed DMA / cancel failure fault injection */
    bool delayed_dma_mode;
    const uint16_t *borrowed_pixels;
    size_t borrowed_count;
    bool dma_verified;
    xiaotai_signal_t dma_done_sig;
    pthread_t dma_thread;
    bool dma_thread_active;
    bool force_wait_fail;
    bool force_cancel_fail;
} g;

static void *mock_dma_reader(void *arg)
{
    (void)arg;
    xiaotai_delay_ms(30);
    bool ok = (g.borrowed_pixels != NULL && g.borrowed_count == 4u &&
               g.borrowed_pixels[0] == 0x1111u && g.borrowed_pixels[3] == 0x4444u);
    for (size_t i = 0; i < g.borrowed_count; ++i) {
        if (g.borrowed_pixels[i] == 0xEEEEu) ok = false;
    }
    g.dma_verified = ok;
    xiaotai_signal_give(&g.dma_done_sig);
    return NULL;
}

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
    assert(g.job_live == 0); /* Adapter must NEVER submit concurrently while an in-flight job exists */
    ++g.submit_count;
    g.last_area = (xiaotai_rect_t){(uint16_t)info->x, (uint16_t)info->y, (uint16_t)info->width, (uint16_t)info->height};
    if (g.submit_err != XIAOTAI_OK) return g.submit_err;
    g.job_live = 1;
    if (g.delayed_dma_mode) {
        g.borrowed_pixels = (const uint16_t *)in;
        g.borrowed_count = info->bytes / sizeof(uint16_t);
        g.dma_verified = false;
        assert(pthread_create(&g.dma_thread, NULL, mock_dma_reader, NULL) == 0);
        g.dma_thread_active = true;
    }
    *job = (xiaotai_job_t *)&s_job_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod)
{
    assert(j == (xiaotai_job_t *)&s_job_tok && g.job_live == 1 && res && prod);
    ++g.wait_count;
    if (g.force_wait_fail) return XIAOTAI_FAIL;
    if (g.delayed_dma_mode) {
        /* Bounded wait simulates timeout while DMA is still reading pixels;
         * UINT32_MAX wait drains until the DMA thread finishes reading. */
        if (ms != UINT32_MAX) return XIAOTAI_ERR_TIMEOUT;
        assert(xiaotai_signal_take(&g.dma_done_sig, 2000));
        g.job_live = 0;
        *res = XIAOTAI_OK;
        *prod = 0;
        return XIAOTAI_OK;
    }
    g.job_live = 0;
    *res = g.wait_result;
    *prod = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_cancel(xiaotai_job_t *j, uint32_t ms)
{
    assert(j == (xiaotai_job_t *)&s_job_tok && g.job_live == 1);
    ++g.cancel_count;
    if (g.force_cancel_fail) return XIAOTAI_FAIL;
    if (g.delayed_dma_mode) {
        if (ms != UINT32_MAX) return XIAOTAI_ERR_TIMEOUT;
        assert(xiaotai_signal_take(&g.dma_done_sig, 2000));
        g.job_live = 0;
        return XIAOTAI_OK;
    }
    g.job_live = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_close(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    assert(s == (xiaotai_stream_t *)&s_disp_tok && g.disp_live > 0);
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

int main(void)
{
    xiaotai_mem_host_clear();
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    assert(xiaotai_signal_init(&g.dma_done_sig) == XIAOTAI_OK);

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

    /* First-frame gate: set_backlight(70) before first present() defers lighting */
    assert(disp->set_backlight(disp->self, 70) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    /* First present completes and automatically releases first-frame gate to 70% (300000 ppm) */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.submit_count == 1 && g.wait_count == 1 && g.last_area.width == 2 && g.last_area.height == 2);
    assert(g.pwm_live == 1 && g.bl_gpio_live == 0 && g.last_ppm == 300000u);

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

    /* P0 regression 1: delayed DMA callback timeout — present() MUST NOT return
     * caller's borrowed pixel buffer until DMA completion is confirmed. */
    g.delayed_dma_mode = true;
    uint16_t *heap_pixels = (uint16_t *)malloc(4u * sizeof(uint16_t));
    assert(heap_pixels != NULL);
    heap_pixels[0] = 0x1111u;
    heap_pixels[1] = 0x2222u;
    heap_pixels[2] = 0x3333u;
    heap_pixels[3] = 0x4444u;
    assert(disp->present(disp->self, &area, heap_pixels) == XIAOTAI_ERR_TIMEOUT);
    /* Immediately poison and free: ASan catches any early return before DMA stops reading */
    memset(heap_pixels, 0xEE, 4u * sizeof(uint16_t));
    free(heap_pixels);
    assert(g.dma_thread_active);
    assert(pthread_join(g.dma_thread, NULL) == 0);
    g.dma_thread_active = false;
    assert(g.dma_verified && g.job_live == 0);
    g.delayed_dma_mode = false;
    /* Subsequent present succeeds cleanly */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK && g.job_live == 0);

    /* P0 regression 2: cancel() non-timeout failure MUST retain inflight_job,
     * refuse concurrent submit with BUSY while still un-reclaimed, and recover
     * once drain succeeds. */
    g.force_wait_fail = true;
    g.force_cancel_fail = true;
    unsigned submits_before = g.submit_count;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_FAIL);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);

    /* Next present tries to drain retained job without calling submit(), returns BUSY */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);

    /* Once stream allows wait() to drain, next present reclaims old job and presents new frame */
    g.force_wait_fail = false;
    g.force_cancel_fail = false;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.submit_count == submits_before + 2u && g.job_live == 0);

    xiaotai_signal_deinit(&g.dma_done_sig);
    puts("hal_display_st7701: ok");
    return 0;
}
