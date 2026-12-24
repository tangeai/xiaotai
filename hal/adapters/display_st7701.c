// SPDX-License-Identifier: MIT
/* L5 HAL display adapter for xiaotai_display_st7701_create()
 * (xiaotai/drivers/display_st7701.h -> xiaotai/hal.h).
 * Bridges the pure C11 L6 ST7701 control plane (hal/drivers/st7701) and the L7
 * display stream (XIAOTAI_CHIP_DISPLAY) without vendor SDK/RTOS headers or
 * heap allocations. */
#include "xiaotai/drivers/display_st7701.h"
#include "xiaotai/hal.h"
#include "../drivers/st7701/st7701.h"

#include <string.h>

#include "xiaotai/port/atomic.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/os.h"

enum {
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
    uint32_t stream_mode;
    uint8_t desired_backlight;
    bool frame_ready;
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

static xiaotai_err_t part_open(void *self, xiaotai_display_handles_t *handles)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) {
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
        if (err != XIAOTAI_OK) return err;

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
            (void)st7701_close(&p->ctrl, ST7701_OPEN_TIMEOUT_MS);
            p->stream = NULL;
            return err;
        }
        p->inflight_job = NULL;
        p->desired_backlight = 0u;
        p->frame_ready = false;
        p->open = true;
    }
    if (handles) memset(handles, 0, sizeof(*handles));
    return XIAOTAI_OK;
}

static xiaotai_err_t part_set_backlight(void *self, uint8_t percent)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open) return XIAOTAI_ERR_INVALID_STATE;
    if (percent > 100u) return XIAOTAI_ERR_INVALID_ARG;

    p->desired_backlight = percent;
    /* First-frame gate: defer lighting the panel until a valid frame has been
     * presented so uninitialized scanout RAM never flashes white. */
    if (!p->frame_ready) {
        return percent == 0u ? st7701_set_backlight_percent(&p->ctrl, 0u, ST7701_IO_TIMEOUT_MS) : XIAOTAI_OK;
    }
    return st7701_set_backlight_percent(&p->ctrl, percent, ST7701_IO_TIMEOUT_MS);
}

/* Reclaim any retained in-flight job before starting a new transfer or after a
 * timed-out wait. Never discards inflight_job until wait() or cancel() returns
 * XIAOTAI_OK (chip-interface.md §四类硬件通道 item 3; hal.h present()). */
static xiaotai_err_t drain_inflight(st7701_part_t *p, uint32_t timeout_ms, xiaotai_err_t *job_result)
{
    if (!p->inflight_job) return XIAOTAI_OK;
    xiaotai_err_t res = XIAOTAI_OK;
    uint32_t produced = 0u;
    xiaotai_err_t err = p->disp_ops->wait(p->inflight_job, timeout_ms, &res, &produced);
    if (err == XIAOTAI_OK) {
        p->inflight_job = NULL;
        if (job_result) *job_result = res;
        return XIAOTAI_OK;
    }
    if (p->disp_ops->cancel) {
        xiaotai_err_t cerr = p->disp_ops->cancel(p->inflight_job, timeout_ms);
        if (cerr == XIAOTAI_OK) {
            p->inflight_job = NULL;
            return err;
        }
        /* Hardware DMA may still be reading the borrowed pixel buffer: block
         * until wait() or cancel() confirms DMA release before returning. */
        if (err == XIAOTAI_ERR_TIMEOUT || cerr == XIAOTAI_ERR_TIMEOUT) {
            xiaotai_err_t drain_err = p->disp_ops->wait(p->inflight_job, UINT32_MAX, &res, &produced);
            if (drain_err == XIAOTAI_OK) {
                p->inflight_job = NULL;
                return err;
            }
            if (cerr == XIAOTAI_ERR_TIMEOUT &&
                p->disp_ops->cancel(p->inflight_job, UINT32_MAX) == XIAOTAI_OK) {
                p->inflight_job = NULL;
                return err;
            }
            return drain_err;
        }
        return cerr;
    }
    return err;
}

static xiaotai_err_t part_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    st7701_part_t *p = (st7701_part_t *)self;
    if (!p) return XIAOTAI_ERR_INVALID_ARG;
    if (!p->open || !p->stream) return XIAOTAI_ERR_INVALID_STATE;
    if (!area || !pixels || !area->width || !area->height) return XIAOTAI_ERR_INVALID_ARG;
    if ((uint64_t)area->x + (uint64_t)area->width > (uint64_t)p->cfg.native_width ||
        (uint64_t)area->y + (uint64_t)area->height > (uint64_t)p->cfg.native_height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (p->stream_mode == XIAOTAI_DISPLAY_FULL &&
        (area->x != 0u || area->y != 0u || area->width != p->cfg.native_width || area->height != p->cfg.native_height))
        return XIAOTAI_ERR_INVALID_ARG;

    /* If a previous job could not be released by the stream, try reclaiming it
     * first; never drop it or submit concurrently while it remains in flight. */
    if (p->inflight_job) {
        (void)drain_inflight(p, ST7701_IO_TIMEOUT_MS, NULL);
        if (p->inflight_job) return XIAOTAI_ERR_BUSY;
    }

    const uint64_t stride = (uint64_t)area->width * 2ULL;
    const uint64_t bytes = stride * (uint64_t)area->height;
    if (bytes == 0ULL || bytes > UINT32_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_buffer_t buf = {
        .struct_size = sizeof(buf),
        .capacity = (uint32_t)bytes,
        .bytes = (uint32_t)bytes,
        .stride = (uint32_t)stride,
        .x = area->x,
        .y = area->y,
        .width = area->width,
        .height = area->height,
    };
    xiaotai_job_t *job = NULL;
    xiaotai_err_t err = p->disp_ops->submit(p->stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0u, &job);
    if (err != XIAOTAI_OK) return err;
    p->inflight_job = job;

    xiaotai_err_t result = XIAOTAI_OK;
    err = drain_inflight(p, ST7701_IO_TIMEOUT_MS, &result);
    if (err != XIAOTAI_OK) return err;
    if (result != XIAOTAI_OK) return result;

    if (!p->frame_ready) {
        err = st7701_frame_ready(&p->ctrl, p->desired_backlight, ST7701_IO_TIMEOUT_MS);
        if (err != XIAOTAI_OK) return err;
        p->frame_ready = true;
    }
    return XIAOTAI_OK;
}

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
    p->stream_mode = mode;
    p->desired_backlight = 0u;
    p->frame_ready = false;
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

    *out = &p->part;
    return XIAOTAI_OK;
}
