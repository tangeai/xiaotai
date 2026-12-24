// SPDX-License-Identifier: MIT
/* L5 adapter contract tests for xiaotai_display_st7701_create()
 * (hal/drivers/include/xiaotai/drivers/display_st7701.h -> hal/adapters/display_st7701.c). */
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai_mem_host.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int s_dsi_tok, s_disp_tok, s_job_tok, s_gpio_tok, s_pwm_tok;
static struct {
    int dsi_live, disp_live, gpio_live, pwm_live;
    unsigned dcs_count, submit_count, wait_count;
    uint32_t last_ppm;
    xiaotai_err_t disp_open_err;
    xiaotai_err_t submit_err;
    xiaotai_err_t wait_result;
    bool hide_display_cap;
    xiaotai_rect_t last_area;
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
    (void)pin; (void)dir; (void)init; (void)ms;
    ++g.gpio_live;
    *out = (xiaotai_gpio_t *)&s_gpio_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_gpio_write(xiaotai_gpio_t *p, uint32_t lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_gpio_read(xiaotai_gpio_t *p, uint32_t *lvl, uint32_t ms)
{
    (void)p; (void)lvl; (void)ms;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t m_gpio_close(xiaotai_gpio_t *p)
{
    assert(p == (xiaotai_gpio_t *)&s_gpio_tok && g.gpio_live > 0);
    --g.gpio_live;
    return XIAOTAI_OK;
}

static xiaotai_err_t m_pwm_open(uint32_t pin, xiaotai_pwm_t **out)
{
    (void)pin;
    ++g.pwm_live;
    *out = (xiaotai_pwm_t *)&s_pwm_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_pwm_set(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *ahz, uint32_t *appm)
{
    (void)p;
    g.last_ppm = ppm;
    *ahz = hz;
    *appm = ppm;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_pwm_close(xiaotai_pwm_t *p)
{
    assert(p == (xiaotai_pwm_t *)&s_pwm_tok && g.pwm_live > 0);
    --g.pwm_live;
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
    ++g.submit_count;
    g.last_area = (xiaotai_rect_t){(uint16_t)info->x, (uint16_t)info->y, (uint16_t)info->width, (uint16_t)info->height};
    if (g.submit_err != XIAOTAI_OK) return g.submit_err;
    *job = (xiaotai_job_t *)&s_job_tok;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_wait(xiaotai_job_t *j, uint32_t ms, xiaotai_err_t *res, uint32_t *prod)
{
    (void)ms;
    assert(j == (xiaotai_job_t *)&s_job_tok && res && prod);
    ++g.wait_count;
    *res = g.wait_result;
    *prod = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_cancel(xiaotai_job_t *j, uint32_t ms)
{
    (void)j; (void)ms;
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
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.gpio_live == 0 && g.pwm_live == 0);

    /* Descriptor: 480x800 rotated 270 deg -> logical 800x480, rotation = 3 quarter turns */
    assert(disp->desc.width == 800 && disp->desc.height == 480 && disp->desc.rotation == 3);
    assert(disp->desc.pixel == XIAOTAI_PIXEL_RGB565 && !disp->desc.touch);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) != 0);

    /* Before open: backlight and present return INVALID_STATE */
    uint16_t pixels[4] = {1, 2, 3, 4};
    xiaotai_rect_t area = {0, 0, 2, 2};
    assert(disp->set_backlight(disp->self, 50) == XIAOTAI_ERR_INVALID_STATE);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_INVALID_STATE);

    /* Failed open (display stream open fails) rolls back ST7701 control completely */
    g.disp_open_err = XIAOTAI_ERR_NO_MEM;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_NO_MEM);
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.gpio_live == 0 && g.pwm_live == 0);
    g.disp_open_err = XIAOTAI_OK;

    /* Successful open leaves backlight off (active_low -> 1,000,000 ppm) */
    xiaotai_display_handles_t handles;
    memset(&handles, 0xA5, sizeof(handles));
    assert(disp->open(disp->self, &handles) == XIAOTAI_OK);
    assert(g.dsi_live == 1 && g.disp_live == 1 && g.gpio_live == 1 && g.pwm_live == 1);
    assert(g.last_ppm == 1000000u && handles.panel == NULL && handles.touch == NULL);

    /* Idempotent second open */
    unsigned dcs_before = g.dcs_count;
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK && g.dcs_count == dcs_before);

    /* Present in native frame (480x800) */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.submit_count == 1 && g.wait_count == 1 && g.last_area.width == 2 && g.last_area.height == 2);
    /* Out-of-native-bounds rejected (481 > native_width 480) */
    xiaotai_rect_t oob = {479, 0, 2, 2};
    assert(disp->present(disp->self, &oob, pixels) == XIAOTAI_ERR_INVALID_ARG);
    assert(disp->present(disp->self, NULL, pixels) == XIAOTAI_ERR_INVALID_ARG);

    /* Backlight control */
    assert(disp->set_backlight(disp->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    assert(disp->set_backlight(disp->self, 60) == XIAOTAI_OK && g.last_ppm == 400000u);
    assert(disp->set_backlight(disp->self, 0) == XIAOTAI_OK && g.last_ppm == 1000000u);
    assert(disp->set_backlight(disp->self, 100) == XIAOTAI_OK && g.last_ppm == 0u);
    assert(xiaotai_mem_host_allocations() == 0);

    puts("hal_display_st7701: ok");
    return 0;
}
