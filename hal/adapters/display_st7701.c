// SPDX-License-Identifier: MIT
/* L5 HAL display adapter for xiaotai_display_st7701_create()
 * (xiaotai/drivers/display_st7701.h -> xiaotai/hal.h).
 * Bridges the pure C11 L6 ST7701 control plane (hal/drivers/st7701) and the L7
 * display stream (XIAOTAI_CHIP_DISPLAY) without vendor SDK/RTOS headers. */
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"
#include "../drivers/st7701/st7701.h"

/* Standalone panel consumers do not link the HAL display engine. */
#if __has_include("hal_display_strip.h")
#include "hal_display_strip.h"
#define ST7701_ENGINE_STRIP 1
#endif

#include <stdint.h>
#include <string.h>

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

enum {
    ST7701_STRIP_BYTES = 120 * 800 * 2, /* one rotated RGB565 band */
    ST7701_STRIP_ALIGN = 128,       /* DMA2D burst and L2 cache-line alignment */
    ST7701_PART_SLOTS = 4,
    ST7701_OPEN_TIMEOUT_MS = 2000,
    ST7701_IO_TIMEOUT_MS = 1000,
};

typedef struct {
    atomic_bool allocated;
    xiaotai_display_t part;
    xiaotai_display_st7701_config_t cfg;
    st7701_t ctrl;
    const xiaotai_display_ops_t *disp_ops;
    xiaotai_stream_t *stream;
    xiaotai_job_t *inflight_job; /* retained until wait()/cancel() succeeds */
    uint8_t *strip;              /* private aligned staging strip; retained while DMA pending */
    size_t strip_cap;
    uint8_t *video;
    size_t video_cap;
    uint8_t *retired_video; /* detached until the stream returns its job */
#ifdef ST7701_ENGINE_STRIP
    hal_display_strip_provider_t provider;
#endif
    uint32_t strip_align;
    uint32_t stream_mode;
    uint16_t first_frame_y;     /* contiguous full-width rows [0, first_frame_y) flushed */
    uint16_t first_frame_y_rev; /* contiguous full-width rows [nh - first_frame_y_rev, nh) flushed */
    uint16_t first_frame_x;     /* contiguous full-height cols [0, first_frame_x) flushed */
    uint16_t first_frame_x_rev; /* contiguous full-height cols [nw - first_frame_x_rev, nw) flushed */
    uint8_t desired_backlight;
    unsigned timeouts, slow, failures;
    bool frame_ready;
    bool dma_locked; /* latched when wait() and cancel() both fail */
    bool starting;
    bool rollback_pending;
    bool retained; /* failed open_bound() could not release hardware */
    bool open;
} st7701_part_t;

static st7701_part_t s_parts[ST7701_PART_SLOTS];

static bool valid_cap(const xiaotai_chip_cap_t *cap, uint32_t id, size_t ops_size, uint32_t min_limit)
{
    return cap && cap->struct_size >= sizeof(*cap) && cap->id == id && cap->major == 1u &&
           cap->ops && cap->ops_size >= ops_size && cap->limit >= min_limit;
}

static bool valid_rotation(uint16_t rot)
{
    return rot == 0u || rot == 90u || rot == 180u || rot == 270u;
}

static xiaotai_err_t drain_inflight(st7701_part_t *p, uint32_t timeout_ms, xiaotai_err_t *job_result);

static void release_buffers(st7701_part_t *p)
{
    xiaotai_mem_free(p->video);
    p->video = NULL;
    p->video_cap = 0;
    if (p->strip) {
        xiaotai_mem_free(p->strip);
        p->strip = NULL;
        p->strip_cap = 0u;
    }
}

static xiaotai_err_t bring_up_panel(st7701_part_t *p)
{
    const st7701_config_t ctrl_cfg = {
        .endpoint = p->cfg.endpoint,
        .native_width = p->cfg.native_width,
        .native_height = p->cfg.native_height,
        .rotation = p->cfg.rotation,
        .reset_pin = p->cfg.reset_pin,
        .backlight_pin = p->cfg.backlight_pin,
        .backlight_hz = p->cfg.backlight_hz,
        .backlight_active_low = p->cfg.backlight_active_low,
    };
    xiaotai_err_t err = st7701_driver.open(&p->ctrl, p->cfg.query, &ctrl_cfg, ST7701_OPEN_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        p->rollback_pending = p->ctrl.fault || p->ctrl.dsi || p->ctrl.reset_gpio ||
                              p->ctrl.bl_gpio || p->ctrl.bl_pwm;
        return err;
    }

    const xiaotai_stream_config_t scfg = {
        .struct_size = sizeof(scfg),
        .endpoint = p->cfg.endpoint,
        .mode = p->stream_mode,
        .format = XIAOTAI_FORMAT_RGB565LE,
        .width = p->cfg.native_width,
        .height = p->cfg.native_height,
    };
    uint32_t alignment = 0u;
    err = p->disp_ops->open(&scfg, &p->stream, &alignment);
    if (err != XIAOTAI_OK) {
        /* A timed-out cross-core open can still own the bus. Retry this
         * rollback before trying to initialize the same controller again. */
        p->stream = NULL;
        p->rollback_pending = st7701_close(&p->ctrl, ST7701_OPEN_TIMEOUT_MS) != XIAOTAI_OK;
        return err;
    }
    uint32_t align = ST7701_STRIP_ALIGN;
    if (alignment > align && (alignment & (alignment - 1u)) == 0u) align = alignment;
    p->strip_align = align;
    p->inflight_job = NULL;
    p->first_frame_y = 0u;
    p->first_frame_y_rev = 0u;
    p->first_frame_x = 0u;
    p->first_frame_x_rev = 0u;
    p->desired_backlight = 0u;
    p->frame_ready = false;
    p->dma_locked = false;
    return XIAOTAI_OK;
}

/* Never tear down stream/panel while a DMA job is still in flight or locked. */
static xiaotai_err_t release_panel(st7701_part_t *p)
{
    if (p->inflight_job) {
        (void)drain_inflight(p, 0u, NULL);
        if (p->inflight_job || p->dma_locked) return XIAOTAI_ERR_BUSY;
    } else if (p->dma_locked) {
        return XIAOTAI_ERR_BUSY;
    }
#ifdef ST7701_ENGINE_STRIP
    hal_display_strip_unregister(&p->provider);
#endif
    release_buffers(p);
    xiaotai_err_t first = XIAOTAI_OK;
    if (p->stream) {
        xiaotai_err_t se = p->disp_ops->close(p->stream, ST7701_OPEN_TIMEOUT_MS);
        if (se == XIAOTAI_OK) p->stream = NULL;
        else first = se;
    }
    if (!p->stream) {
        xiaotai_err_t ce = st7701_close(&p->ctrl, ST7701_OPEN_TIMEOUT_MS);
        if (ce != XIAOTAI_OK && first == XIAOTAI_OK) first = ce;
    }
    return first;
}

/* Only a binder that released its handles permits deferred rollback. */
static bool can_open(st7701_part_t *p)
{
    if (p->starting || p->retained) return false;
    if (p->rollback_pending) {
        if (release_panel(p) != XIAOTAI_OK) return false;
        p->rollback_pending = false;
    } else if (p->inflight_job || p->dma_locked) {
        (void)drain_inflight(p, 0u, NULL);
        if (!p->inflight_job && !p->dma_locked) release_buffers(p);
    }
    return !p->inflight_job && !p->dma_locked;
}

static void mark_open(st7701_part_t *p)
{
    p->open = true;
#ifdef ST7701_ENGINE_STRIP
    if (p->stream_mode == XIAOTAI_DISPLAY_REGION) hal_display_strip_register(&p->provider);
#endif
}

static xiaotai_err_t part_open(void *self, xiaotai_display_handles_t *handles)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!can_open(p)) return XIAOTAI_ERR_BUSY;
    if (!p->open) {
        xiaotai_err_t err = bring_up_panel(p);
        if (err != XIAOTAI_OK) return err;
        mark_open(p);
    }
    if (handles) memset(handles, 0, sizeof(*handles));
    return XIAOTAI_OK;
}

static xiaotai_err_t part_open_bound(void *self, xiaotai_display_bind_fn bind, void *ctx)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p || !bind) return XIAOTAI_ERR_INVALID_ARG;
    if (!can_open(p)) return XIAOTAI_ERR_BUSY;

    const bool was_open = p->open;
    if (!was_open) {
        xiaotai_err_t err = bring_up_panel(p);
        if (err != XIAOTAI_OK) return err;
    }
    p->starting = true;
    xiaotai_display_handles_t handles = {0};
    bool released = false;
    xiaotai_err_t berr = bind(ctx, &handles, &released);
    p->starting = false;

    if (berr == XIAOTAI_OK) {
        mark_open(p);
        return XIAOTAI_OK;
    }
    if (!was_open) {
        /* Roll back only if binder released handles AND no DMA job is locked.
         * When handles were released while DMA is still pending, defer rollback
         * until a later open confirms the in-flight transfer drained. */
        if (!released) {
            if (!p->inflight_job && !p->dma_locked) release_buffers(p);
            p->retained = true;
        } else {
            p->rollback_pending = p->inflight_job || p->dma_locked || release_panel(p) != XIAOTAI_OK;
        }
    }
    return berr;
}

static xiaotai_err_t part_set_backlight(void *self, uint8_t percent)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100u) return XIAOTAI_ERR_INVALID_ARG;

    /* HAL displays have no close operation. Explicit blanking resets the
     * idle region cache, but never retires a loan on behalf of the stream. */
    if (!percent) {
        if (p->inflight_job) (void)drain_inflight(p, 0u, NULL);
        if (!p->inflight_job && !p->dma_locked) release_buffers(p);
    }
    p->desired_backlight = percent;
    /* First-frame gate: defer lighting the panel until a valid frame has been
     * presented so uninitialized scanout RAM never flashes white. */
    if (!p->frame_ready) {
        return percent == 0u ? st7701_set_backlight_percent(&p->ctrl, 0u, ST7701_IO_TIMEOUT_MS) : XIAOTAI_OK;
    }
    return st7701_set_backlight_percent(&p->ctrl, percent, ST7701_IO_TIMEOUT_MS);
}

/* Reclaim any retained in-flight job with bounded waits only.
 * Never discards inflight_job until wait() or cancel() returns XIAOTAI_OK.
 * If BOTH wait() and cancel() fail (hardware fault), do NOT block/spin
 * indefinitely: latch dma_locked = true, retain inflight_job, and return the
 * error immediately so subsequent submissions and panel teardown are refused
 * until the job genuinely drains or the system resets. */
static xiaotai_err_t drain_inflight(st7701_part_t *p, uint32_t timeout_ms, xiaotai_err_t *job_result)
{
    if (!p->inflight_job) {
        p->dma_locked = false;
        return XIAOTAI_OK;
    }
    xiaotai_err_t res = XIAOTAI_OK;
    uint32_t produced = 0u;
    xiaotai_err_t err = p->disp_ops->wait(p->inflight_job, timeout_ms, &res, &produced);
    if (err != XIAOTAI_OK && (!p->disp_ops->cancel ||
        p->disp_ops->cancel(p->inflight_job, 0u) != XIAOTAI_OK)) {
        p->dma_locked = true;
        return err;
    }
    if (err == XIAOTAI_OK && job_result) *job_result = res;
    p->inflight_job = NULL;
    p->dma_locked = false;
    if (p->retired_video) {
        xiaotai_mem_free(p->retired_video);
        p->retired_video = NULL;
    }
    return err;
}

/* Track contiguous first-frame coverage from any full panel edge so a
 * standalone bottom-right 2x2 patch or gapped strip never unlocks the
 * backlight early. Supports single full-screen flush, top-to-bottom or
 * bottom-to-top full-width horizontal bands (0°/180°), and left-to-right or
 * right-to-left full-height vertical bands (90°/270°). */
static bool advance_first_frame(st7701_part_t *p, const xiaotai_rect_t *area)
{
    const uint32_t nw = p->cfg.native_width;
    const uint32_t nh = p->cfg.native_height;
    const uint32_t x0 = area->x;
    const uint32_t y0 = area->y;
    const uint32_t x1 = x0 + area->width;
    const uint32_t y1 = y0 + area->height;

    if (x0 == 0u && x1 >= nw) {
        if (y0 <= p->first_frame_y && y1 > p->first_frame_y) {
            p->first_frame_y = (uint16_t)(y1 > nh ? nh : y1);
        }
        const uint32_t bot_edge = nh - p->first_frame_y_rev;
        if (y1 >= bot_edge && y0 < bot_edge) {
            p->first_frame_y_rev = (uint16_t)(nh - y0);
        }
    }
    if (y0 == 0u && y1 >= nh) {
        if (x0 <= p->first_frame_x && x1 > p->first_frame_x) {
            p->first_frame_x = (uint16_t)(x1 > nw ? nw : x1);
        }
        const uint32_t right_edge = nw - p->first_frame_x_rev;
        if (x1 >= right_edge && x0 < right_edge) {
            p->first_frame_x_rev = (uint16_t)(nw - x0);
        }
    }
    return p->first_frame_y >= nh || p->first_frame_y_rev >= nh ||
           p->first_frame_x >= nw || p->first_frame_x_rev >= nw;
}

static unsigned elapsed_ms(int64_t start)
{
    return (unsigned)((xiaotai_time_us() - start) / 1000);
}

static void report_transfer(st7701_part_t *p, unsigned copy, unsigned submit, unsigned wait, unsigned total,
                            xiaotai_err_t err)
{
    if (err == XIAOTAI_OK && total < 40U) return;
    const unsigned n = err == XIAOTAI_ERR_TIMEOUT ? ++p->timeouts :
                       err == XIAOTAI_OK ? ++p->slow : ++p->failures;
    if (n != 1U && n % 64U != 0U) return;
    XIAOTAI_LOGW("st7701", "stage=transfer sw_ms=%u submit_ms=%u wait_ms=%u total_ms=%u pending=%u err=%d timeouts=%u slow=%u failures=%u",
                 copy, submit, wait, total, (unsigned)(p->inflight_job != NULL), (int)err,
                 p->timeouts, p->slow, p->failures);
}

static xiaotai_err_t prepare_buffer(st7701_part_t *p, size_t bytes, uint8_t **data, size_t *capacity)
{
    /* If a previous job is still in flight / locked after wait+cancel double
     * failure, poll non-blockingly first; refuse new submissions with BUSY
     * until the stream confirms DMA release. */
    if (p->inflight_job || p->dma_locked) {
        (void)drain_inflight(p, 0u, NULL);
        if (p->inflight_job || p->dma_locked) return XIAOTAI_ERR_BUSY;
        release_buffers(p); /* never recycle a quarantined strip */
    }

    const size_t mask = p->strip_align - 1U;
    if (bytes > SIZE_MAX - mask) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t need = (bytes + mask) & ~mask;
    if (*data && *capacity >= need) return XIAOTAI_OK;
    xiaotai_mem_free(*data);
    *data = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, p->strip_align, need);
    *capacity = *data ? need : 0;
    if (!*data) return XIAOTAI_ERR_NO_MEM;
    return XIAOTAI_OK;
}

static xiaotai_err_t part_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if ((!p->open && !p->starting) || !p->stream) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || !area->width || !area->height) return XIAOTAI_ERR_INVALID_ARG;
    if ((uint64_t)area->x + (uint64_t)area->width > (uint64_t)p->cfg.native_width ||
        (uint64_t)area->y + (uint64_t)area->height > (uint64_t)p->cfg.native_height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (p->stream_mode == XIAOTAI_DISPLAY_FULL &&
        (area->x != 0u || area->y != 0u || area->width != p->cfg.native_width || area->height != p->cfg.native_height))
        return XIAOTAI_ERR_INVALID_ARG;

    const uint32_t stride = (uint32_t)area->width * 2u;
    const uint32_t total_bytes = stride * (uint32_t)area->height;
    const bool video = pixels == p->video;
    uint32_t chunk_cap = total_bytes;
    if (!video && p->stream_mode == XIAOTAI_DISPLAY_REGION && chunk_cap > ST7701_STRIP_BYTES) {
        chunk_cap = stride > ST7701_STRIP_BYTES ? stride : ST7701_STRIP_BYTES;
    }
    const uint32_t rows = chunk_cap / stride;
    const uint32_t max_chunk_rows = area->height < rows ? area->height : rows;
    const uint32_t chunk_bytes = stride * max_chunk_rows;
    /* Only the serialized renderer can hold the exact private slot. Other
     * sources (including aligned caller buffers) always use staging. */
    const bool owned = video || pixels == p->strip;
    if (owned && (p->inflight_job || p->dma_locked)) return XIAOTAI_ERR_BUSY;
    if (owned && (chunk_bytes != total_bytes || total_bytes > (video ? p->video_cap : p->strip_cap)))
        return XIAOTAI_ERR_INVALID_SIZE;
    /* An owned slot was already prepared before rotation. Keep the exact
     * allocation intact from acquisition through the stream submission. */
    xiaotai_err_t err = owned ? XIAOTAI_OK : prepare_buffer(p, chunk_bytes, &p->strip, &p->strip_cap);
    if (err != XIAOTAI_OK) return err;

    /* One budget across all strips. Cancel only polls after a failed
     * wait and never renews the timeout for the same transfer. */
    const int64_t start = xiaotai_time_us();
    int64_t copy_us = 0, submit_us = 0, wait_us = 0;
    for (uint32_t y = 0u; y < area->height; ) {
        if (elapsed_ms(start) >= ST7701_IO_TIMEOUT_MS) {
            err = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        const uint32_t remaining = area->height - y;
        const uint32_t height = remaining < max_chunk_rows ? remaining : max_chunk_rows;
        const xiaotai_buffer_t buf = {
            .struct_size = sizeof(buf),
            .capacity = stride * height,
            .bytes = stride * height,
            .stride = stride,
            .x = area->x,
            .y = area->y + y,
            .width = area->width,
            .height = height,
        };
        const int64_t copy_start = xiaotai_time_us();
        if (!owned) memcpy(p->strip, (const uint8_t *)pixels + (size_t)y * (size_t)stride, buf.bytes);
        xiaotai_job_t *job = NULL;
        const int64_t submit_start = xiaotai_time_us();
        copy_us += submit_start - copy_start;
        err = p->disp_ops->submit(p->stream, video ? p->video : p->strip, &buf, NULL, NULL, 0u, &job);
        submit_us += xiaotai_time_us() - submit_start;
        if (err != XIAOTAI_OK) break;
        p->inflight_job = job;

        xiaotai_err_t result = XIAOTAI_OK;
        const unsigned spent = elapsed_ms(start);
        const int64_t wait_start = xiaotai_time_us();
        err = drain_inflight(p, spent < ST7701_IO_TIMEOUT_MS ? ST7701_IO_TIMEOUT_MS - spent : 0, &result);
        wait_us += xiaotai_time_us() - wait_start;
        if (err != XIAOTAI_OK) break;
        if (result != XIAOTAI_OK) {
            err = result;
            break;
        }
        y += height;
    }
    if (video && p->inflight_job) {
        p->retired_video = p->video;
        p->video = NULL;
        p->video_cap = 0;
    }
    report_transfer(p, (unsigned)(copy_us / 1000), (unsigned)(submit_us / 1000),
                    (unsigned)(wait_us / 1000), elapsed_ms(start), err);
    /* Keep the high-water REGION strip across short tails and UI patches.
     * FULL-only streams still return their much larger frame allocation. */
    if (!p->inflight_job && !p->dma_locked &&
        (err != XIAOTAI_OK || p->stream_mode != XIAOTAI_DISPLAY_REGION))
        release_buffers(p);
    if (err != XIAOTAI_OK) return err;

    /* First-frame gate: unlock backlight only after contiguous coverage from
     * (0, 0) reaches the full panel extent (single full-screen or continuous
     * bands), preventing a standalone bottom-right 2x2 patch from lighting early. */
    if (!p->frame_ready && advance_first_frame(p, area)) {
        err = st7701_frame_ready(&p->ctrl, p->desired_backlight, ST7701_IO_TIMEOUT_MS);
        if (err != XIAOTAI_OK) {
            release_buffers(p);
            return err;
        }
        p->frame_ready = true;
    }
    return XIAOTAI_OK;
}

#ifdef ST7701_ENGINE_STRIP
static xiaotai_err_t acquire_video(void *self, const xiaotai_rect_t *area, hal_display_strip_t *out)
{
    st7701_part_t *p = self;
    if (!p->open || p->starting || !p->stream || !p->frame_ready) return XIAOTAI_ERR_NOT_SUPPORTED;
    /* The stream handles tall sub-quarter bands with CPU scanout writes.
     * Leave those to the ordinary renderer instead of claiming a DMA loan. */
    if ((uint32_t)area->x + area->width > p->cfg.native_width ||
        (uint32_t)area->y + area->height > p->cfg.native_height ||
        (area->height >= 32 && area->width * 4U < p->cfg.native_width)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const size_t bytes = (size_t)area->width * area->height * 2U;
    xiaotai_err_t err = prepare_buffer(p, bytes, &p->video, &p->video_cap);
    if (!err) *out = (hal_display_strip_t){.data = &p->video, .capacity = &p->video_cap};
    return err;
}

static xiaotai_err_t acquire_strip(void *self, size_t bytes, hal_display_strip_t *out)
{
    st7701_part_t *p = self;
    if (!bytes || bytes > ST7701_STRIP_BYTES) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!p->open || p->starting || !p->stream) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = prepare_buffer(p, bytes, &p->strip, &p->strip_cap);
    if (!err) *out = (hal_display_strip_t){.data = &p->strip, .capacity = &p->strip_cap};
    return err;
}
#endif

xiaotai_err_t xiaotai_display_st7701_create(const xiaotai_display_st7701_config_t *config,
                                            const struct xiaotai_display **out)
{
    if (!config || !out || !config->query || !config->native_width || !config->native_height ||
        !valid_rotation(config->rotation) || config->reset_pin < -1 || config->backlight_pin < -1 ||
        (config->reset_pin >= 0 && config->reset_pin == config->backlight_pin) ||
        (config->backlight_pin < 0 && config->backlight_hz != 0u))
        return XIAOTAI_ERR_INVALID_ARG;

    const uint64_t frame_bytes = (uint64_t)config->native_width * (uint64_t)config->native_height * 2ULL;
    if (frame_bytes == 0ULL || frame_bytes > UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;

    const bool use_pwm = config->backlight_pin >= 0 && config->backlight_hz > 0u;
    const bool use_bl_gpio = config->backlight_pin >= 0 && config->backlight_hz == 0u;
    /* Active-low PWM also uses GPIO to hold the backlight HIGH (OFF) before
     * first frame and during close/rollback so PWM open/close never drives LOW. */
    const bool need_gpio = config->reset_pin >= 0 || use_bl_gpio || (use_pwm && config->backlight_active_low);

    const xiaotai_chip_cap_t *dsi_cap = config->query(XIAOTAI_CHIP_DSI);
    const xiaotai_chip_cap_t *disp_cap = config->query(XIAOTAI_CHIP_DISPLAY);
    const xiaotai_chip_cap_t *gpio_cap = need_gpio ? config->query(XIAOTAI_CHIP_GPIO) : NULL;
    const xiaotai_chip_cap_t *pwm_cap = use_pwm ? config->query(XIAOTAI_CHIP_PWM) : NULL;

    if (!valid_cap(dsi_cap, XIAOTAI_CHIP_DSI, sizeof(xiaotai_dsi_ops_t), 16u) ||
        !valid_cap(disp_cap, XIAOTAI_CHIP_DISPLAY, sizeof(xiaotai_display_ops_t), (uint32_t)frame_bytes) ||
        (need_gpio && !valid_cap(gpio_cap, XIAOTAI_CHIP_GPIO, sizeof(xiaotai_gpio_ops_t), 0u)) ||
        (use_pwm && !valid_cap(pwm_cap, XIAOTAI_CHIP_PWM, sizeof(xiaotai_pwm_ops_t), config->backlight_hz)))
        return XIAOTAI_ERR_NOT_SUPPORTED;

    const xiaotai_dsi_ops_t *dsi_ops = (const xiaotai_dsi_ops_t *)dsi_cap->ops;
    const xiaotai_display_ops_t *disp_ops = (const xiaotai_display_ops_t *)disp_cap->ops;
    const xiaotai_gpio_ops_t *gpio_ops = gpio_cap ? (const xiaotai_gpio_ops_t *)gpio_cap->ops : NULL;
    const xiaotai_pwm_ops_t *pwm_ops = pwm_cap ? (const xiaotai_pwm_ops_t *)pwm_cap->ops : NULL;

    const uint32_t mode = (disp_cap->features & XIAOTAI_DISPLAY_REGION) ? XIAOTAI_DISPLAY_REGION
                        : (disp_cap->features & XIAOTAI_DISPLAY_FULL)   ? XIAOTAI_DISPLAY_FULL
                                                                        : 0u;
    if (!mode || !dsi_ops->open || !dsi_ops->write_dcs || !dsi_ops->close ||
        !disp_ops->open || !disp_ops->submit || !disp_ops->wait || !disp_ops->cancel || !disp_ops->close ||
        (need_gpio && (!gpio_ops->open || !gpio_ops->write || !gpio_ops->close)) ||
        (use_pwm && (!pwm_ops->open || !pwm_ops->set || !pwm_ops->close)))
        return XIAOTAI_ERR_NOT_SUPPORTED;

    st7701_part_t *p = NULL;
    for (size_t i = 0; i < ST7701_PART_SLOTS; ++i) {
        if (!atomic_exchange(&s_parts[i].allocated, true)) {
            p = &s_parts[i];
            break;
        }
    }
    if (!p) return XIAOTAI_ERR_NO_MEM;

    memset(&p->part, 0, sizeof(p->part));
    memset(&p->ctrl, 0, sizeof(p->ctrl));
    p->cfg = *config;
    p->disp_ops = disp_ops;
    p->stream = NULL;
    p->inflight_job = NULL;
    p->strip = NULL;
    p->strip_cap = 0u;
    p->strip_align = ST7701_STRIP_ALIGN;
    p->stream_mode = mode;
    p->first_frame_y = 0u;
    p->first_frame_y_rev = 0u;
    p->first_frame_x = 0u;
    p->first_frame_x_rev = 0u;
    p->desired_backlight = 0u;
    p->frame_ready = false;
    p->dma_locked = false;
    p->starting = false;
    p->rollback_pending = false;
    p->retained = false;
    p->open = false;

    const bool swapped = (config->rotation == 90u || config->rotation == 270u);
    p->part.desc = (xiaotai_display_desc_t){
        .width = swapped ? config->native_height : config->native_width,
        .height = swapped ? config->native_width : config->native_height,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .touch = false,
        .round = false,
        .render = mode == XIAOTAI_DISPLAY_REGION ? XIAOTAI_RENDER_PARTIAL : XIAOTAI_RENDER_FULL,
        .rotation = (uint8_t)(config->rotation / 90u),
        .buffers = 0u,
        .buffer_align = 4u,
        .transfer_pixels = 0u,
        .flags = use_pwm ? XIAOTAI_DISPLAY_DIMMABLE : 0u,
    };
    p->part.open = part_open;
    p->part.set_backlight = part_set_backlight;
    p->part.present = part_present;
    p->part.read_touch = NULL;
    p->part.self = p;
    p->part.open_bound = part_open_bound;
#ifdef ST7701_ENGINE_STRIP
    p->provider = (hal_display_strip_provider_t){.display = &p->part, .acquire = acquire_strip,
                                                 .acquire_video = acquire_video};
#endif

    *out = &p->part;
    return XIAOTAI_OK;
}
