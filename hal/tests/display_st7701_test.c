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
#include "xiaotai_os_host.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Standalone panel tests reuse the hardware doubles without the engine. */
#ifdef XIAOTAI_HAL_STRIP_TEST
#include <unistd.h>
#include "hal_display_strip.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_live.h"
#include "ppa_internal.h"
#include "driver/ppa.h"

static xiaotai_display_t view;
static const xiaotai_display_t *board_display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &view : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.display = board_display};
    return &ops;
}
#endif

static int s_dsi_tok, s_disp_tok, s_job_tok, s_rst_tok, s_bl_gpio_tok, s_pwm_tok;
static struct {
    int dsi_live, disp_live, rst_live, bl_gpio_live, pwm_live;
    int bl_pin_level;
    int job_live;
    const uint8_t *dma_source;
    uint32_t dma_bytes;
    const uint16_t *expected_frame;
    unsigned next_y;
    unsigned dcs_count, submit_count, wait_count, cancel_count, disp_close_count;
    unsigned bl_gpio_write_count;
    int64_t bl_gpio_write_outstanding;
    uint32_t last_ppm;
    uint32_t last_wait_ms;
    xiaotai_err_t disp_open_err;
    xiaotai_err_t dsi_write_err;
    unsigned dsi_close_fail_count;
    bool open_pending;
    unsigned submit_delay_ms;
    xiaotai_err_t submit_err;
    xiaotai_err_t wait_result;
    xiaotai_err_t bl_gpio_write_err;
    bool hide_display_cap;
    bool full_only_cap;
    xiaotai_rect_t last_area;

    /* Fault injection for wait + cancel double-failure lock */
    xiaotai_err_t force_wait_err;
    xiaotai_err_t force_cancel_err;
    unsigned fail_wait_on_submit; /* 0: immediate when force_wait_err != OK; >0: trigger on that submit # */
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
    if (g.dsi_write_err != XIAOTAI_OK) return g.dsi_write_err;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_dsi_close(xiaotai_dsi_t *b)
{
    assert(b == (xiaotai_dsi_t *)&s_dsi_tok && g.dsi_live > 0 && g.disp_live == 0);
    if (g.dsi_close_fail_count) {
        --g.dsi_close_fail_count;
        return XIAOTAI_FAIL;
    }
    if (g.open_pending) return XIAOTAI_ERR_BUSY;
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
    if (p == (xiaotai_gpio_t *)&s_bl_gpio_tok) {
        ++g.bl_gpio_write_count;
        if (g.bl_gpio_write_err != XIAOTAI_OK) {
            g.bl_gpio_write_outstanding = xiaotai_mem_host_outstanding();
            return g.bl_gpio_write_err;
        }
        g.bl_pin_level = lvl ? 1 : 0;
    }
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
    assert((uintptr_t)in % 128u == 0u);
    if (g.expected_frame) {
        assert(info->x == 0u && info->y == g.next_y && info->width == 480u);
        assert(info->height > 0u && info->height <= 800u - g.next_y);
        assert(info->bytes == info->height * info->stride);
        assert(memcmp(in, g.expected_frame + (size_t)g.next_y * 480u, info->bytes) == 0);
        g.next_y += info->height;
        assert(g.pwm_live == 0);
    }
    xiaotai_os_host_advance_us(1000 * g.submit_delay_ms);
    g.dma_source = in;
    g.dma_bytes = info->bytes;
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
    if (g.force_wait_err != XIAOTAI_OK &&
        (g.fail_wait_on_submit == 0u || g.submit_count >= g.fail_wait_on_submit))
        return g.force_wait_err;
    g.job_live = 0;
    *res = g.wait_result;
    *prod = 0;
    return XIAOTAI_OK;
}
static xiaotai_err_t m_disp_cancel(xiaotai_job_t *j, uint32_t ms)
{
    assert(j == (xiaotai_job_t *)&s_job_tok && g.job_live == 1);
    assert(ms == 0); /* wait already spent the transfer budget */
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
    static const xiaotai_chip_cap_t disp_cap_full = {
        sizeof(disp_cap_full), XIAOTAI_CHIP_DISPLAY, 1, 0, 0,
        XIAOTAI_DISPLAY_FULL, 480u * 800u * 2u, sizeof(disp_ops), &disp_ops
    };
    switch (id) {
    case XIAOTAI_CHIP_DSI: return &dsi_cap;
    case XIAOTAI_CHIP_GPIO: return &gpio_cap;
    case XIAOTAI_CHIP_PWM: return &pwm_cap;
    case XIAOTAI_CHIP_DISPLAY:
        if (g.hide_display_cap) return NULL;
        return g.full_only_cap ? &disp_cap_full : &disp_cap;
    default: return NULL;
    }
}

typedef struct {
    const xiaotai_display_t *disp;
    bool present_before_fail;
    bool set_released;
    xiaotai_err_t present_err;
    int64_t present_elapsed_us;
    int64_t outstanding_before_return;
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
        const size_t bytes = 120u * 800u * sizeof(uint16_t);
        uint16_t *px = (uint16_t *)malloc(bytes);
        assert(px != NULL);
        memset(px, 0x5A, bytes);
        xiaotai_rect_t a = {0, 0, 120, 800};
        int64_t pt0 = xiaotai_time_us();
        ctx->present_err = ctx->disp->present(ctx->disp->self, &a, px);
        /* Caller frees its pixels immediately after present() returns (hal.h contract). */
        memset(px, 0xCC, bytes);
        free(px);
        ctx->present_elapsed_us = xiaotai_time_us() - pt0;
    }
    ctx->outstanding_before_return = xiaotai_mem_host_outstanding();
    *released = ctx->set_released;
    return XIAOTAI_FAIL;
}

typedef struct {
    const xiaotai_display_t *disp;
    const uint16_t *full_pixels;
    bool fail_frame_ready;
} first_frame_bind_ctx_t;

static xiaotai_err_t first_frame_binder(void *arg, const xiaotai_display_handles_t *handles, bool *released)
{
    first_frame_bind_ctx_t *ctx = (first_frame_bind_ctx_t *)arg;
    assert(handles && handles->panel == NULL && handles->touch == NULL && released);
    xiaotai_rect_t full_rect = {0, 0, 480, 800};
    if (ctx->fail_frame_ready) {
        /* st7701_frame_ready() failure must release the cached strip with no leak
         * and leave frame_ready false. */
        g.expected_frame = ctx->full_pixels;
        g.next_y = 0u;
        g.bl_gpio_write_count = 0u;
        g.bl_gpio_write_outstanding = -1;
        g.bl_gpio_write_err = XIAOTAI_FAIL;
        assert(ctx->disp->present(ctx->disp->self, &full_rect, ctx->full_pixels) == XIAOTAI_FAIL);
        assert(g.next_y == 800u && g.submit_count == 4u);
        assert(g.bl_gpio_write_count >= 1u && g.bl_gpio_write_outstanding == 1);
        assert(!g.job_live && xiaotai_mem_host_outstanding() == 0);
        g.expected_frame = NULL;
        g.bl_gpio_write_err = XIAOTAI_OK;
        /* A second full-screen present still hits st7701_frame_ready() (faulted -> INVALID_STATE)
         * and keeps zero leaked strips. */
        assert(ctx->disp->present(ctx->disp->self, &full_rect, ctx->full_pixels) == XIAOTAI_ERR_INVALID_STATE);
        assert(xiaotai_mem_host_outstanding() == 0);
    } else {
        uint16_t pixels[4] = {1, 2, 3, 4};
        xiaotai_rect_t bottom_right_2x2 = {478, 798, 2, 2};
        /* OOM on private strip allocation must fail cleanly without calling submit() or borrowing pixels. */
        xiaotai_mem_host_fail_nth(1);
        assert(ctx->disp->present(ctx->disp->self, &bottom_right_2x2, pixels) == XIAOTAI_ERR_NO_MEM);
        assert(g.submit_count == 0u && xiaotai_mem_host_outstanding() == 0);
        /* Bottom-right 2x2 alone still does not unlock */
        assert(ctx->disp->present(ctx->disp->self, &bottom_right_2x2, pixels) == XIAOTAI_OK);
        assert(g.bl_gpio_write_count == 0u && g.pwm_live == 0 && g.bl_pin_level == 1);
        assert(xiaotai_mem_host_outstanding() == 1);
        /* Single full-screen present triggers st7701_frame_ready() after 4-chunk submit */
        g.expected_frame = ctx->full_pixels;
        g.next_y = 0u;
        assert(ctx->disp->present(ctx->disp->self, &full_rect, ctx->full_pixels) == XIAOTAI_OK);
        assert(g.next_y == 800u && g.submit_count == 5u && g.bl_gpio_write_count == 1u);
        assert(xiaotai_mem_host_outstanding() == 1); /* rollback releases it */
    }
    *released = true;
    return XIAOTAI_FAIL;
}

static void check_region_cache(const xiaotai_display_t *disp, uint16_t *pixels)
{
    for (unsigned i = 0; i < 120u * 800u; ++i) pixels[i] = (uint16_t)(i ^ (i >> 12));
    const uint16_t heights[] = {654, 654, 800, 800, 654};
    const uint8_t *cached = NULL;
    for (unsigned i = 0; i < sizeof(heights) / sizeof(heights[0]); ++i) {
        const xiaotai_rect_t band = {120, 0, 120, heights[i]};
        const unsigned submits = g.submit_count, waits = g.wait_count;
        const uint32_t allocations = xiaotai_mem_host_allocations();
        pixels[0] = (uint16_t)i;
        assert(disp->present(disp->self, &band, pixels) == XIAOTAI_OK);
        assert(g.submit_count == submits + 1u && g.wait_count == waits + 1u);
        assert(g.last_area.x == band.x && g.last_area.y == band.y);
        assert(g.last_area.width == band.width && g.last_area.height == band.height);
        assert(g.dma_bytes == 240u * band.height && g.dma_source != (const uint8_t *)pixels);
        assert(xiaotai_mem_host_outstanding() == 1);
        assert(memcmp(g.dma_source, pixels, g.dma_bytes) == 0);
        if (i == 0u || i == 2u) {
            assert(xiaotai_mem_host_allocations() == allocations + 1u);
            cached = g.dma_source;
        } else {
            assert(xiaotai_mem_host_allocations() == allocations && g.dma_source == cached);
        }
    }
}

/* Only an explicit display blank releases the idle high-water allocation. */
static void check_idle_cleanup(const xiaotai_display_t *disp)
{
    const xiaotai_rect_t patch = {0, 0, 1, 1};
    const uint16_t pixel = 0;
    assert(xiaotai_mem_host_outstanding() == 1);
    const uint32_t allocations = xiaotai_mem_host_allocations();
    g.expected_frame = NULL;
    assert(disp->present(disp->self, &patch, &pixel) == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocations);
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(disp->set_backlight(disp->self, 0) == XIAOTAI_OK);
    assert(!g.job_live && xiaotai_mem_host_outstanding() == 0);
}

/* OOM while growing an existing cached strip must free the old strip first,
 * return NO_MEM without borrowing caller pixels or submitting, and leave no
 * dangling pointer on the next successful present. */
static void check_cached_strip_growth_oom(const xiaotai_display_t *disp, uint16_t *pixels)
{
    for (unsigned i = 0; i < 120u * 800u; ++i) pixels[i] = (uint16_t)(0x3000u ^ i);
    const xiaotai_rect_t smaller = {120, 0, 120, 654};
    const xiaotai_rect_t larger = {120, 0, 120, 800};

    assert(xiaotai_mem_host_outstanding() == 0);
    assert(disp->present(disp->self, &smaller, pixels) == XIAOTAI_OK);
    assert(xiaotai_mem_host_outstanding() == 1);

    const unsigned submits_before = g.submit_count;
    const uint32_t allocs_before = xiaotai_mem_host_allocations();
    xiaotai_mem_host_fail_nth(1);
    assert(disp->present(disp->self, &larger, pixels) == XIAOTAI_ERR_NO_MEM);
    assert(g.submit_count == submits_before);
    assert(xiaotai_mem_host_allocations() == allocs_before + 1u);
    assert(xiaotai_mem_host_fail_pending() == 0);
    assert(!g.job_live && xiaotai_mem_host_outstanding() == 0);

    /* Next present must allocate a fresh private strip cleanly (no dangling pointer). */
    assert(disp->present(disp->self, &larger, pixels) == XIAOTAI_OK);
    assert(g.submit_count == submits_before + 1u);
    assert(g.dma_bytes == 120u * 800u * 2u && g.dma_source != (const uint8_t *)pixels);
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(memcmp(g.dma_source, pixels, g.dma_bytes) == 0);
    check_idle_cleanup(disp);
}

#ifdef XIAOTAI_HAL_STRIP_TEST
static const xiaotai_ui_surface_rect_t video_rect = {80, 0, 640, 480};

static void check_video_errors(xiaotai_hal_live_video_presenter_t p, xiaotai_live_video_frame_t src)
{
    const unsigned before = g.submit_count, hw = mock_ppa_submits();
    const xiaotai_ui_surface_rect_t *dst = &video_rect;
    assert(p.present_video_rect(NULL, &src, dst, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(p.present_video_rect(p.ctx, NULL, dst, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(p.present_video_rect(p.ctx, &src, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_live_video_frame_t bad[7];
    for (unsigned i = 0; i < 7; ++i) bad[i] = src;
    bad[0].pixels = NULL;
    bad[1].width = 0;
    bad[2].height = 0;
    bad[3].rotation_deg = 360;
    bad[4].width = UINT16_MAX;
    bad[5].size--;
    bad[6].stride_bytes = UINT32_MAX;
    bad[6].size = UINT32_MAX;
    for (unsigned i = 0; i < 7; ++i)
        assert(p.present_video_rect(p.ctx, &bad[i], dst, 0) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_ui_surface_rect_t invalid[] = {{0,0,0,1}, {0,0,1,0}, {65535,0,2,2},
                                                {0,65535,2,2}, {161,0,640,480}, {0,1,640,480}};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
        assert(p.present_video_rect(p.ctx, &src, &invalid[i], 0) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_ui_surface_rect_t tiny = {0,0,19,14};
    assert(p.present_video_rect(p.ctx, &src, &tiny, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    view.desc.pixel = XIAOTAI_PIXEL_RGB888;
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    view.desc.pixel = XIAOTAI_PIXEL_RGB565;
    view.desc.flags |= XIAOTAI_DISPLAY_EVEN_AREAS;
    const xiaotai_ui_surface_rect_t odd = {0,1,640,479};
    assert(p.present_video_rect(p.ctx, &src, &odd, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    view.desc.flags &= ~XIAOTAI_DISPLAY_EVEN_AREAS;
    --src.stride_bytes;
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_NOT_SUPPORTED);
    mock_ppa_sync_fail(true);
    ++src.stride_bytes;
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_FAIL);
    mock_ppa_sync_fail(false);
    assert(g.submit_count == before && mock_ppa_submits() == hw);
}

static void check_video_timeout(xiaotai_hal_live_video_presenter_t p, xiaotai_live_video_frame_t src,
                                const xiaotai_live_display_t *live)
{
    const xiaotai_ui_surface_rect_t *dst = &video_rect;
    const uint8_t *original = src.pixels;
    unsigned submits = g.submit_count;
    uint8_t *heap = malloc(src.size);
    assert(heap);
    memset(heap, 0x37, src.size);
    src.pixels = heap;
    mock_ppa_defer();
    const int64_t start = xiaotai_time_us();
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - start >= 90000 && xiaotai_time_us() - start < 500000);
    free(heap);
    const ppa_srm_oper_config_t delayed = *mock_last_srm();
    src.pixels = original;
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits && ((const uint8_t *)delayed.in.buffer)[0] == 0x37);
    memset(delayed.out.buffer, 0x11, delayed.out.buffer_size);
    const uint16_t patch[4] = {1,2,3,4};
    assert(!live->present(0, 0, 2, 2, patch) && g.dma_source != delayed.out.buffer);
    assert(((const uint8_t *)delayed.out.buffer)[0] == 0x11);
    mock_ppa_complete();
    assert(!p.present_video_rect(p.ctx, &src, dst, 0));

    heap = malloc(src.size);
    assert(heap);
    memset(heap, 0x74, src.size);
    src.pixels = heap;
    g.force_wait_err = g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(g.job_live && g.last_wait_ms >= 990 && g.last_wait_ms <= 1000);
    free(heap);
    src.pixels = original;
    submits = g.submit_count;
    const unsigned hw = mock_ppa_submits();
    assert(p.present_video_rect(p.ctx, &src, dst, 0) == XIAOTAI_ERR_BUSY);
    assert(live->present(0, 0, 2, 2, patch) == XIAOTAI_ERR_BUSY);
    assert(!view.set_backlight(view.self, 0));
    assert(g.job_live && g.last_wait_ms == 0 && g.submit_count == submits && mock_ppa_submits() == hw);
    assert(g.dma_source == mock_last_srm()->out.buffer && g.dma_source[307200] == 0 && g.dma_source[307680] == 0x55);
    const unsigned allocations = xiaotai_mem_host_allocations();
    g.force_wait_err = g.force_cancel_err = XIAOTAI_OK;
    assert(!p.present_video_rect(p.ctx, &src, dst, 0));
    assert(xiaotai_mem_host_allocations() == allocations + 1 && !g.job_live);
}

static void check_video(const xiaotai_live_display_t *live)
{
    const xiaotai_hal_live_video_presenter_t p = xiaotai_hal_live_video_presenter();
    assert(p.present_video_rect && p.ctx);
    static uint16_t pixels[239][323];
    for (unsigned y = 0; y < 239; ++y)
        for (unsigned x = 0; x < 323; ++x) pixels[y][x] = (uint16_t)(y * 323 + x);
    xiaotai_live_video_frame_t src = {
        .pixels = (uint8_t *)pixels, .size = sizeof(pixels), .stride_bytes = sizeof(*pixels),
        .width = 321, .height = 239, .swap_bytes = true,
    };
    const unsigned before = g.submit_count, hw = mock_ppa_submits();
    const void *cached = NULL;
    FILE *capture = tmpfile();
    const int saved = dup(STDERR_FILENO);
    assert(capture && saved >= 0 && dup2(fileno(capture), STDERR_FILENO) >= 0);
    unsetenv("XIAOTAI_HOST_LOG_QUIET");
    for (unsigned i = 0; i < 4; ++i) {
        src.rotation_deg = 90 * i;
        assert(!p.present_video_rect(p.ctx, &src, &video_rect, 0x13b7));
        const ppa_srm_oper_config_t *s = mock_last_srm();
        assert(mock_ppa_submits() == hw + i + 1 && g.submit_count == before + i + 1);
        assert(g.dma_bytes == 614400 && g.dma_source == s->out.buffer);
        assert(g.last_area.x == 0 && g.last_area.y == 80 && g.last_area.width == 480 && g.last_area.height == 640);
        assert(!cached || cached == g.dma_source);
        cached = g.dma_source;
        assert(s->in.buffer != src.pixels && s->in.pic_w == 321 && s->byte_swap);
        for (unsigned y = 0; y < src.height; ++y)
            assert(!memcmp((const uint16_t *)s->in.buffer + 321 * y, pixels[y], 642));
        assert(s->rotation_angle == 3 - i && !s->mirror_x && !s->mirror_y && !s->rgb_swap);
        const unsigned q = i % 2 ? 23 : 31;
        assert(s->scale_x == q / 16.0f && s->scale_x == s->scale_y);
        /* Round down the logical origin, then map 270 degrees CCW. */
        const unsigned w = i % 2 ? 461 : 463, h = i % 2 ? 343 : 621;
        const unsigned left = (481 - w) / 2, top = (640 - h) / 2;
        assert(s->out.block_offset_x == left && s->out.block_offset_y == top);
        for (unsigned y = 0; y < 640; ++y)
            for (unsigned x = 0; x < 480; ++x) {
                const bool inside = x - left < w && y - top < h;
                assert(((const uint16_t *)g.dma_source)[y * 480 + x] == (inside ? 0x5555 : 0x13b7));
            }
    }
    xiaotai_os_host_advance_us(2000000);
    assert(p.present_video_rect(p.ctx, NULL, &video_rect, 0) == XIAOTAI_ERR_INVALID_ARG);
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(capture);
    char line[256];
    unsigned logs = 0;
    while (fgets(line, sizeof(line), capture)) {
        if (!strstr(line, "direct_video")) continue;
        ++logs;
        assert(strstr(line, "n=5 ") && strstr(line, "in_copy_us=") && strstr(line, "ppa_hw_us="));
        assert(strstr(line, "dsi_us=") && strstr(line, "total_us=") && strstr(line, "err=1"));
    }
    assert(logs == 1);
    fclose(capture);
    /* The 90-degree board view puts the odd remainder on native top.
     * Test both the smallest hardware step and an exact, borderless fit. */
    view.desc.rotation = 1;
    src.rotation_deg = 0;
    const xiaotai_ui_surface_rect_t small = {11, 25, 21, 15};
    assert(!p.present_video_rect(p.ctx, &src, &small, 0x95ac));
    const ppa_srm_oper_config_t *s = mock_last_srm();
    assert(s->rotation_angle == PPA_SRM_ROTATION_ANGLE_90 && s->scale_x == 1.0f / 16);
    assert(s->out.block_offset_x == 0 && s->out.block_offset_y == 1);
    assert(g.last_area.x == 25 && g.last_area.y == 768 && g.dma_bytes == 21 * 15 * 2);
    const uint16_t *out = (const uint16_t *)g.dma_source;
    for (unsigned i = 0; i < 21 * 15; ++i)
        assert(out[i] == (i < 15 || i % 15 == 14 ? 0x95ac : 0x5555));
    xiaotai_live_video_frame_t exact = src;
    exact.width = 320;
    exact.height = 224;
    exact.swap_bytes = false;
    const xiaotai_ui_surface_rect_t fit = {0, 0, 640, 448};
    assert(!p.present_video_rect(p.ctx, &exact, &fit, 0xffff));
    assert(s->scale_x == 2.0f && s->scale_y == 2.0f && !s->byte_swap);
    assert(g.dma_source == cached && g.dma_bytes == 640 * 448 * 2);
    assert(g.dma_source[0] == 0x55 && g.dma_source[g.dma_bytes - 1] == 0x55);
    view.desc.rotation = 3;
    check_video_errors(p, src);
    check_video_timeout(p, src, live);
}

static void check_panel_view(const xiaotai_display_t *panel, const xiaotai_display_t *other)
{
    /* Generated boards publish a value copy with their own descriptor flags. */
    view = *panel;
    view.desc.flags |= XIAOTAI_DISPLAY_FULL_UI_CAPABLE;
    uint32_t needs = 0;
    xiaotai_live_display_t live = {0};
    assert(!xiaotai_hal_live_prepare(&needs, &live) && live.strip_rows == 120);
    static uint16_t pixels[800 * 120];
    unsigned submits = g.submit_count;
    for (unsigned y = 0; y < 480; y += 120) {
        assert(!live.present(0, y, 800, 120, pixels));
        const ppa_srm_oper_config_t *srm = mock_last_srm();
        assert(srm->in.buffer != pixels && srm->out.buffer == g.dma_source);
        ++submits;
        assert(g.submit_count == submits && g.dma_bytes == sizeof(pixels));
        assert(g.dma_source[0] == 0x55 && g.dma_source[sizeof(pixels) - 1] == 0x55);
    }
    hal_display_strip_t slot, second;
    assert(!hal_display_strip_acquire(&view, sizeof(pixels), &slot) && *slot.data == g.dma_source);
    xiaotai_display_t copy = *other;
    assert(copy.self != view.self && copy.present == view.present);
    assert(!hal_display_strip_acquire(&copy, 128, &second) && *second.data != *slot.data);
    assert(!copy.set_backlight(copy.self, 0) && !*second.data && *slot.data == g.dma_source);
    copy.self = NULL;
    assert(hal_display_strip_acquire(&copy, 128, &second) == XIAOTAI_ERR_NOT_SUPPORTED && !second.data);
    copy = view;
    copy.present = NULL;
    assert(hal_display_strip_acquire(&copy, 128, &second) == XIAOTAI_ERR_NOT_SUPPORTED && !second.data);
    check_video(&live);
    assert(!view.set_backlight(view.self, 0));
    xiaotai_hal_live_test_stop();
    xt_ppa_test_reset();
    assert(!xiaotai_mem_host_outstanding());
}
#endif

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
    /* Core-0 helper still owns the bus when the initial open times out. */
    g.disp_open_err = XIAOTAI_ERR_TIMEOUT;
    g.open_pending = true;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_TIMEOUT && g.dsi_live == 1);
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_BUSY && g.dsi_live == 1);
    g.open_pending = false;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_TIMEOUT && g.dsi_live == 0);
    g.disp_open_err = XIAOTAI_OK;

    /* Failed bring_up_panel() rollback (disp_ops->open fails AND st7701_close fails)
     * must latch rollback_pending so subsequent open() retries release_panel()
     * (returning BUSY while close still fails) instead of stranding handles forever. */
    g.disp_open_err = XIAOTAI_ERR_NO_MEM;
    g.dsi_close_fail_count = 2u;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_NO_MEM);
    assert(g.dsi_live == 1 && g.disp_live == 0 && g.rst_live == 0 && g.bl_gpio_live == 0);
    assert(g.dsi_close_fail_count == 1u);
    g.disp_open_err = XIAOTAI_OK;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(g.dsi_live == 1 && g.disp_live == 0 && g.dsi_close_fail_count == 0u);
    /* Retry once close recovers: release_panel() cleans up retained DSI, then bring_up runs. */
    g.disp_open_err = XIAOTAI_ERR_NO_MEM;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_NO_MEM);
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.rst_live == 0 && g.bl_gpio_live == 0);
    g.disp_open_err = XIAOTAI_OK;

    /* Failed st7701_driver.open() whose internal rollback also fails must likewise
     * defer rollback retry via rollback_pending instead of returning INVALID_STATE. */
    g.dsi_write_err = XIAOTAI_FAIL;
    g.dsi_close_fail_count = 2u;
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(g.dsi_live == 1 && g.disp_live == 0 && g.dsi_close_fail_count == 1u);
    g.dsi_write_err = XIAOTAI_OK;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(g.dsi_live == 1 && g.disp_live == 0 && g.dsi_close_fail_count == 0u);
    g.disp_open_err = XIAOTAI_ERR_NO_MEM;
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_NO_MEM);
    assert(g.dsi_live == 0 && g.disp_live == 0 && g.rst_live == 0 && g.bl_gpio_live == 0);
    g.disp_open_err = XIAOTAI_OK;

#ifdef XIAOTAI_HAL_STRIP_TEST
    hal_display_strip_t slot;
    assert(hal_display_strip_acquire(disp, 128, &slot) == XIAOTAI_ERR_NOT_SUPPORTED && !slot.data);
#endif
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
    g.submit_delay_ms = 75;
    assert(disp->present(disp->self, &bottom_right_2x2, pixels) == XIAOTAI_OK);
    assert(g.last_wait_ms > 0 && g.last_wait_ms <= 925);
    g.submit_delay_ms = 0;
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK);
    assert(g.last_area.width == 2 && g.last_area.height == 2);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    xiaotai_rect_t bottom_corner = {0, 798, 2, 2};
    assert(disp->present(disp->self, &bottom_corner, pixels) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_gpio_live == 1 && g.bl_pin_level == 1);

    static uint16_t full_pixels[480 * 800];
    const xiaotai_rect_t tail = {454, 73, 26, 654};
    const unsigned before = xiaotai_mem_host_allocations();
    for (unsigned i = 0; i < 100; ++i) {
        full_pixels[0] = (uint16_t)i;
        assert(disp->present(disp->self, &tail, full_pixels) == XIAOTAI_OK);
        assert(xiaotai_mem_host_allocations() == before + 1);
        assert(xiaotai_mem_host_outstanding() == 1 && g.dma_bytes == 34008u);
        assert(!memcmp(g.dma_source, full_pixels, g.dma_bytes));
    }
    check_region_cache(disp, full_pixels);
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
    assert(xiaotai_mem_host_outstanding() == 0);
    assert(disp->set_backlight(disp->self, 100) == XIAOTAI_OK && g.last_ppm == 0u);
    assert(xiaotai_mem_host_outstanding() == 0);

#ifdef XIAOTAI_HAL_STRIP_TEST
    /* Only the adapter's own slot can feed a single transfer directly. */
    assert(hal_display_strip_acquire(disp, 0, &slot) == XIAOTAI_ERR_NOT_SUPPORTED && !slot.data);
    assert(hal_display_strip_acquire(disp, 192001, &slot) == XIAOTAI_ERR_NOT_SUPPORTED && !slot.data);
    assert(!hal_display_strip_acquire(disp, 192000, &slot) && slot.data && *slot.capacity == 192000 && *slot.data);
    const unsigned count = xiaotai_mem_host_allocations();
    const xiaotai_rect_t band = {120, 0, 120, 654};
    for (unsigned i = 0; i < 4; ++i) {
        assert(!hal_display_strip_acquire(disp, 157056, &slot));
        memset(*slot.data, (int)i, 156960);
        assert(!disp->present(disp->self, &band, *slot.data));
        assert(g.dma_source == *slot.data && g.dma_source[0] == i);
    }
    assert(xiaotai_mem_host_allocations() == count);
    g.force_wait_err = g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    assert(disp->present(disp->self, &band, *slot.data) == XIAOTAI_ERR_TIMEOUT);
    assert(hal_display_strip_acquire(disp, 192000, &slot) == XIAOTAI_ERR_BUSY && !slot.data);
    assert(g.dma_source[0] == 3 && xiaotai_mem_host_outstanding() == 1);
    g.force_wait_err = g.force_cancel_err = XIAOTAI_OK;
    assert(!hal_display_strip_acquire(disp, 192000, &slot) && *slot.data);
    assert(xiaotai_mem_host_allocations() == count + 1);
    g.force_wait_err = g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    assert(disp->present(disp->self, &band, *slot.data) == XIAOTAI_ERR_TIMEOUT);
    assert(!disp->set_backlight(disp->self, 0) && xiaotai_mem_host_outstanding() == 1);
    g.force_wait_err = g.force_cancel_err = XIAOTAI_OK;
    assert(!disp->set_backlight(disp->self, 0) && !xiaotai_mem_host_outstanding());
#endif
    /* Double-failure lock 1 (wait TIMEOUT + cancel TIMEOUT):
     * Must return error immediately without infinite wait, lock state, retain
     * the private DMA buffer untouched after caller overwrites/frees pixels,
     * reject subsequent present() and open() with BUSY (no secondary submit),
     * and recover cleanly with zero leaks once DMA finally drains. */
    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    unsigned submits_before = g.submit_count;
    int64_t t0 = xiaotai_time_us();
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 200000); /* bounded, never hangs */
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);
    assert(g.dma_source != (const uint8_t *)pixels && g.dma_bytes == sizeof(pixels));
    assert(xiaotai_mem_host_outstanding() == 1);

    /* Caller immediately overwrites its pixel buffer after present() returns. */
    pixels[0] = 99u;
    pixels[1] = 88u;
    const uint16_t expected[] = {1, 2, 3, 4};
    assert(memcmp(g.dma_source, expected, sizeof(expected)) == 0);

    assert(disp->set_backlight(disp->self, 0) == XIAOTAI_OK);
    assert(xiaotai_mem_host_outstanding() == 1);
    /* Locked state rejects new present() non-blockingly without calling submit() */
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits_before + 1u && g.last_wait_ms == 0u && g.job_live == 1);
    assert(disp->open(disp->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(memcmp(g.dma_source, expected, sizeof(expected)) == 0);

    /* Once stream finishes draining, next present reclaims old job and submits new frame
     * (even when the new area is larger than the previously retained private strip). */
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    xiaotai_rect_t larger_area = {0, 0, 120, 654};
    static uint16_t larger_pixels[120 * 654];
    for (unsigned i = 0; i < 120u * 654u; ++i) larger_pixels[i] = (uint16_t)(0x4000u + i);
    const uint32_t before_drain = xiaotai_mem_host_allocations();
    assert(disp->present(disp->self, &larger_area, larger_pixels) == XIAOTAI_OK);
    assert(g.submit_count == submits_before + 2u && g.job_live == 0);
    assert(xiaotai_mem_host_allocations() == before_drain + 1u);
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(memcmp(g.dma_source, larger_pixels, sizeof(larger_pixels)) == 0);

    /* Double-failure lock 2 (wait FAIL + cancel FAIL) with heap-freed caller buffer
     * and late drain via open(). */
    uint16_t *heap_px = (uint16_t *)malloc(sizeof(pixels));
    assert(heap_px != NULL);
    memcpy(heap_px, expected, sizeof(expected));
    g.force_wait_err = XIAOTAI_FAIL;
    g.force_cancel_err = XIAOTAI_FAIL;
    submits_before = g.submit_count;
    assert(disp->present(disp->self, &area, heap_px) == XIAOTAI_FAIL);
    memset(heap_px, 0xEE, sizeof(pixels));
    free(heap_px);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(memcmp(g.dma_source, expected, sizeof(expected)) == 0);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(g.submit_count == submits_before + 1u && g.job_live == 1);
    assert(memcmp(g.dma_source, expected, sizeof(expected)) == 0);
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK && g.job_live == 0);
    assert(xiaotai_mem_host_outstanding() == 0);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK && g.job_live == 0);
    assert(xiaotai_mem_host_outstanding() == 1);

    /* Wait timeout where cancel() succeeds releases strip immediately (no lock, no leak). */
    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(g.job_live == 0 && xiaotai_mem_host_outstanding() == 0);
    g.force_wait_err = XIAOTAI_OK;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK && xiaotai_mem_host_outstanding() == 1);

    /* Submit error and job result error both clean up strip cleanly. */
    g.submit_err = XIAOTAI_FAIL;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_FAIL);
    assert(g.job_live == 0 && xiaotai_mem_host_outstanding() == 0);
    g.submit_err = XIAOTAI_OK;
    g.wait_result = XIAOTAI_FAIL;
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_FAIL);
    assert(g.job_live == 0 && xiaotai_mem_host_outstanding() == 0);
    g.wait_result = XIAOTAI_OK;

    /* Mid-frame multi-strip double timeout: chunk 2 of 3 times out; caller frees
     * its 480x500 input buffer immediately; chunk 2's private copy stays intact. */
    xiaotai_rect_t multi_rect = {0, 0, 480, 500};
    const size_t multi_bytes = 480u * 500u * sizeof(uint16_t);
    uint16_t *multi_px = (uint16_t *)malloc(multi_bytes);
    assert(multi_px != NULL);
    for (unsigned i = 0; i < 480u * 500u; ++i) multi_px[i] = (uint16_t)(i ^ 0xA55Au);
    static uint16_t chunk2_snapshot[480 * 200];
    const size_t chunk2_offset_px = 480u * 200u;
    memcpy(chunk2_snapshot, multi_px + chunk2_offset_px, sizeof(chunk2_snapshot));

    submits_before = g.submit_count;
    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    g.fail_wait_on_submit = submits_before + 2u;
    assert(disp->present(disp->self, &multi_rect, multi_px) == XIAOTAI_ERR_TIMEOUT);
    memset(multi_px, 0xDD, multi_bytes);
    free(multi_px);
    assert(g.submit_count == submits_before + 2u && g.job_live == 1);
    assert(g.last_area.y == 200u && g.last_area.height == 200u);
    assert(g.dma_bytes == sizeof(chunk2_snapshot));
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(memcmp(g.dma_source, chunk2_snapshot, sizeof(chunk2_snapshot)) == 0);
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_ERR_BUSY);
    assert(memcmp(g.dma_source, chunk2_snapshot, sizeof(chunk2_snapshot)) == 0);
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    g.fail_wait_on_submit = 0u;
    const uint32_t before_retry = xiaotai_mem_host_allocations();
    assert(disp->present(disp->self, &area, pixels) == XIAOTAI_OK && g.job_live == 0);
    assert(xiaotai_mem_host_allocations() == before_retry + 1u);
    check_idle_cleanup(disp);

    check_cached_strip_growth_oom(disp, full_pixels);

    /* Double-failure teardown refusal, single full-screen REGION flush,
     * st7701_frame_ready() failure cleanup, and retained-state strip cleanup
     * via open_bound(). */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    const xiaotai_display_t *disp2 = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &disp2) == XIAOTAI_OK && disp2 != NULL);

    bind_ctx_t bctx = {.disp = disp2, .present_before_fail = false, .set_released = true};
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(g.disp_close_count == 1u && g.disp_live == 0 && g.dsi_live == 0 && g.job_live == 0);
    assert(xiaotai_mem_host_outstanding() == 0);

    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    bctx = (bind_ctx_t){.disp = disp2, .present_before_fail = true, .set_released = true};
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(bctx.present_err == XIAOTAI_ERR_TIMEOUT && bctx.present_elapsed_us < 100000);
    /* Panel and stream MUST NOT be released while DMA is still locked! */
    assert(g.disp_close_count == 1u && g.disp_live == 1 && g.dsi_live == 1 && g.job_live == 1);
    assert(disp2->open(disp2->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_ERR_BUSY);

    /* Binder already freed its pixels; private copy must remain intact until late completion. */
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(g.dma_bytes == 120u * 800u * 2u);
    for (unsigned i = 0; i < g.dma_bytes; ++i) assert(g.dma_source[i] == 0x5Au);
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(bctx.present_err == XIAOTAI_OK && g.disp_close_count == 3u);
    assert(!g.job_live && !g.disp_live && !g.dsi_live);
    assert(xiaotai_mem_host_outstanding() == 0);

    /* Single full-screen 4-chunk REGION flush and st7701_frame_ready() failure cleanup. */
    for (unsigned i = 0; i < 480u * 800u; ++i) full_pixels[i] = (uint16_t)i;
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    first_frame_bind_ctx_t ff_ctx = {.disp = disp2, .full_pixels = full_pixels, .fail_frame_ready = false};
    assert(disp2->open_bound(disp2->self, first_frame_binder, &ff_ctx) == XIAOTAI_FAIL);
    assert(g.disp_close_count == 1u && !g.disp_live && !g.dsi_live && !g.job_live);
    assert(xiaotai_mem_host_outstanding() == 0);

    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    ff_ctx = (first_frame_bind_ctx_t){.disp = disp2, .full_pixels = full_pixels, .fail_frame_ready = true};
    assert(disp2->open_bound(disp2->self, first_frame_binder, &ff_ctx) == XIAOTAI_FAIL);
    assert(g.disp_close_count == 1u && !g.disp_live && !g.dsi_live && !g.job_live);
    assert(xiaotai_mem_host_outstanding() == 0);

    /* Failed open_bound() entering retained state (released=false) with no active DMA
     * must release any cached private strip so nothing is leaked permanently. */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    bctx = (bind_ctx_t){.disp = disp2, .present_before_fail = true, .set_released = false};
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_FAIL);
    assert(bctx.present_err == XIAOTAI_OK && bctx.outstanding_before_return == 1);
    assert(g.disp_close_count == 0u && g.disp_live == 1 && g.dsi_live == 1 && g.job_live == 0);
    assert(xiaotai_mem_host_outstanding() == 0);
    assert(disp2->open(disp2->self, NULL) == XIAOTAI_ERR_BUSY);
    assert(disp2->open_bound(disp2->self, failing_binder, &bctx) == XIAOTAI_ERR_BUSY);

    /* XIAOTAI_DISPLAY_FULL-only capability (no REGION): partial area rejected,
     * single full-screen submit unlocks backlight, and private strip is never
     * retained across idle full-frame transfers. */
    memset(&g, 0, sizeof(g));
    g.bl_pin_level = -1;
    g.full_only_cap = true;
    const xiaotai_display_t *disp_full_cap = NULL;
    assert(xiaotai_display_st7701_create(&cfg, &disp_full_cap) == XIAOTAI_OK && disp_full_cap != NULL);
    assert(disp_full_cap->desc.render == XIAOTAI_RENDER_FULL);
    assert(disp_full_cap->open(disp_full_cap->self, NULL) == XIAOTAI_OK);
#ifdef XIAOTAI_HAL_STRIP_TEST
    assert(hal_display_strip_acquire(disp_full_cap, 128, &slot) == XIAOTAI_ERR_NOT_SUPPORTED && !slot.data);
#endif
    assert(disp_full_cap->set_backlight(disp_full_cap->self, 50) == XIAOTAI_OK);
    assert(g.pwm_live == 0 && g.bl_pin_level == 1);

    xiaotai_rect_t partial_band = {0, 0, 120, 800};
    assert(disp_full_cap->present(disp_full_cap->self, &partial_band, full_pixels) == XIAOTAI_ERR_INVALID_ARG);
    assert(g.submit_count == 0u && xiaotai_mem_host_outstanding() == 0);

    xiaotai_rect_t full_rect = {0, 0, 480, 800};
    xiaotai_mem_host_fail_nth(1);
    assert(disp_full_cap->present(disp_full_cap->self, &full_rect, full_pixels) == XIAOTAI_ERR_NO_MEM);
    assert(g.submit_count == 0u && xiaotai_mem_host_outstanding() == 0);

    const uint32_t full_allocs0 = xiaotai_mem_host_allocations();
    g.expected_frame = full_pixels;
    assert(disp_full_cap->present(disp_full_cap->self, &full_rect, full_pixels) == XIAOTAI_OK);
    assert(g.next_y == 800u && g.submit_count == 1u && g.dma_bytes == 480u * 800u * 2u);
    assert(g.dma_source != (const uint8_t *)full_pixels);
    assert(g.pwm_live == 1 && g.bl_gpio_live == 0 && g.last_ppm == 500000u);
    assert(xiaotai_mem_host_allocations() == full_allocs0 + 1u);
    assert(xiaotai_mem_host_outstanding() == 0);

    g.expected_frame = NULL;
    assert(disp_full_cap->present(disp_full_cap->self, &full_rect, full_pixels) == XIAOTAI_OK);
    assert(g.submit_count == 2u && g.dma_bytes == 480u * 800u * 2u);
    assert(xiaotai_mem_host_allocations() == full_allocs0 + 2u);
    assert(xiaotai_mem_host_outstanding() == 0);

    /* Wait+cancel double failure in FULL mode still retains strip until DMA drains, then frees it. */
    g.force_wait_err = XIAOTAI_ERR_TIMEOUT;
    g.force_cancel_err = XIAOTAI_ERR_TIMEOUT;
    assert(disp_full_cap->present(disp_full_cap->self, &full_rect, full_pixels) == XIAOTAI_ERR_TIMEOUT);
    assert(g.job_live == 1 && xiaotai_mem_host_outstanding() == 1);
    g.force_wait_err = XIAOTAI_OK;
    g.force_cancel_err = XIAOTAI_OK;
    assert(disp_full_cap->open(disp_full_cap->self, NULL) == XIAOTAI_OK);
    assert(g.job_live == 0 && xiaotai_mem_host_outstanding() == 0);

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
    check_idle_cleanup(disp_rtl);
#ifdef XIAOTAI_HAL_STRIP_TEST
    check_panel_view(disp_rtl, disp);
#endif

    puts("hal_display_st7701: ok");
    return 0;
}
