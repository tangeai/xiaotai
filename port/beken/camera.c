// SPDX-License-Identifier: MIT
/* Beken BK7258 DVP camera stream channel (XIAOTAI_CHIP_CAMERA).
 *
 * Supports hardware-encoded Annex B H.264 (XIAOTAI_FORMAT_H264) as well as
 * JPEG/YUYV capture over Armino's DVP controller, including on-demand IDR
 * keyframe resets (DVP_IOCTL_CMD_H264_IDR_RESET).
 *
 * Hardware safety: per bk_avdk_smp 398cab28 dvp_camera_types.h & bk_dvp.c,
 * DVP defaults to controller id=2 (SIM_I2C1, GPIO42/43) and calls bk_i2c_init()
 * inside bk_camera_open() and bk_i2c_deinit() inside bk_camera_close().
 * Both open() and close() hold bk_i2c_shared_lock(sccb_controller), preserve
 * refs/state on close failure rollback, and restore the shared I2C controller
 * for active touch clients after camera close or failed open. */
#include "xiaotai/port/camera.h"
#include "bus_bk.h"
#include "bk_internal.h"
#include "i2c_lock.h"

#include <components/bk_camera_ctlr.h>
#include <components/bk_camera_ctlr_types.h>
#include <components/log.h>
#include <driver/gpio.h>
#include <driver/h264.h>
#include <frame_buffer.h>
#include <gpio_driver.h>
#include <stdatomic.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_CAMERA_MAX_ENDPOINTS 2U
#define BK_CAMERA_QUEUE_DEPTH 4U
#define BK_CAMERA_SCCB_LOCK_TIMEOUT_MS 2000U
#define BK_CAMERA_POWER_SETTLE_MS 100U
#define BK_CAMERA_RESET_PRE_POWER_OFF_MS 20U
#define BK_CAMERA_RESERVE_WIDTH 640U
#define BK_CAMERA_RESERVE_HEIGHT 480U
#define BK_GPIO_INVALID 0xFFU

typedef struct {
    bool configured;
    xiaotai_bk_camera_pins_t pins;
    bk_camera_ctlr_handle_t reserved_ctlr;
    image_format_t reserved_fmt;
    uint32_t reserved_width;
} bk_camera_endpoint_t;

struct xiaotai_loan {
    struct xiaotai_stream *stream;
    frame_buffer_t *frame;
    bool in_use;
};

struct xiaotai_stream {
    uint32_t endpoint;
    uint32_t format;
    image_format_t img_fmt;
    uint32_t width;
    uint32_t height;
    uint32_t sccb_controller;
    int reset_pin;
    int power_pin;
    int shared_power_pin;
    bk_camera_ctlr_handle_t ctlr;
    bool ctlr_reserved;
    xiaotai_mutex_t lock;
    xiaotai_queue_t frames;
    bool opened;
    bool hw_closed;
    bool closing;
    bool hw_ref_held;
    uint32_t active_loans;
    struct xiaotai_loan loan_slot;
};

static bk_camera_endpoint_t s_endpoints[BK_CAMERA_MAX_ENDPOINTS] = {
    {
        .configured = true,
        .pins = {
            .sccb_controller = BK_I2C_SIM_CONTROLLER_DEFAULT,
            .scl_pin = 42,
            .sda_pin = 43,
            .pwdn_pin = 40,
            .reset_pin = 41,
            .power_pin = -1,
            .shared_power_pin = -1,
        },
    },
};

static struct xiaotai_stream *s_active_stream;

static frame_buffer_t *dvp_frame_malloc(image_format_t format, uint32_t size);
static void dvp_frame_complete(image_format_t format, frame_buffer_t *fb, int result);

static const bk_dvp_callback_t s_dvp_cbs = {
    .malloc = dvp_frame_malloc,
    .complete = dvp_frame_complete,
};

static void fill_dvp_ctlr_config(bk_dvp_ctlr_config_t *out, const xiaotai_bk_camera_pins_t *pins,
                                 image_format_t img_fmt, uint32_t width, uint32_t height,
                                 frame_fps_t frame_fps)
{
    *out = (bk_dvp_ctlr_config_t){
        .config = BK_DVP_864X480_30FPS_MJPEG_CONFIG(),
        .cbs = &s_dvp_cbs,
    };
    out->config.img_format = (uint16_t)img_fmt;
    out->config.width = (uint16_t)width;
    out->config.height = (uint16_t)height;
    out->config.fps = (uint32_t)frame_fps;
    out->config.pwdn_pin = pins->pwdn_pin >= 0 ? (uint8_t)pins->pwdn_pin : (uint8_t)BK_GPIO_INVALID;
    out->config.reset_pin = pins->reset_pin >= 0 ? (uint8_t)pins->reset_pin : (uint8_t)BK_GPIO_INVALID;
    out->config.i2c_config.id = (uint8_t)pins->sccb_controller;
    out->config.i2c_config.scl_pin = (uint8_t)pins->scl_pin;
    out->config.i2c_config.sda_pin = (uint8_t)pins->sda_pin;
}

xiaotai_err_t xiaotai_bk_camera_set_pins(uint32_t endpoint, const xiaotai_bk_camera_pins_t *pins)
{
    if (endpoint >= BK_CAMERA_MAX_ENDPOINTS || !pins) return XIAOTAI_ERR_INVALID_ARG;
    if (pins->sccb_controller >= BK_I2C_SHARED_CONTROLLERS) return XIAOTAI_ERR_INVALID_ARG;
    if (s_active_stream != NULL && s_active_stream->endpoint == endpoint) {
        return XIAOTAI_ERR_BUSY;
    }
    bk_camera_endpoint_t *ep = &s_endpoints[endpoint];
    if (ep->reserved_ctlr != NULL && memcmp(&ep->pins, pins, sizeof(*pins)) != 0) {
        (void)bk_camera_delete(ep->reserved_ctlr);
        ep->reserved_ctlr = NULL;
        ep->reserved_fmt = IMAGE_UNKNOW;
        ep->reserved_width = 0U;
    }
    ep->pins = *pins;
    ep->configured = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_bk_camera_reserve(uint32_t endpoint)
{
    if (endpoint >= BK_CAMERA_MAX_ENDPOINTS || !s_endpoints[endpoint].configured) {
        return XIAOTAI_ERR_NOT_FOUND;
    }
    bk_camera_endpoint_t *ep = &s_endpoints[endpoint];
    if (ep->reserved_ctlr != NULL) return XIAOTAI_OK;

    bk_dvp_ctlr_config_t dvp_cfg;
    fill_dvp_ctlr_config(&dvp_cfg, &ep->pins, IMAGE_H264,
                         BK_CAMERA_RESERVE_WIDTH, BK_CAMERA_RESERVE_HEIGHT, FPS20);
    const avdk_err_t rc = bk_camera_dvp_ctlr_new(&ep->reserved_ctlr, &dvp_cfg);
    if (rc != AVDK_ERR_OK) {
        ep->reserved_ctlr = NULL;
        BK_LOGE("bk_cam", "DVP H264 reservation failed rc=%d bytes=%u\n",
                (int)rc, (unsigned)(BK_CAMERA_RESERVE_WIDTH * 32U * 2U));
        return XIAOTAI_ERR_NO_MEM;
    }
    ep->reserved_fmt = IMAGE_H264;
    ep->reserved_width = BK_CAMERA_RESERVE_WIDTH;
    BK_LOGI("bk_cam", "DVP H264 controller reserved bytes=%u\n",
            (unsigned)(BK_CAMERA_RESERVE_WIDTH * 32U * 2U));
    return XIAOTAI_OK;
}

static bool pin_is_valid(int pin)
{
    return pin >= 0 && (uint32_t)pin < BK_GPIO_INVALID;
}

/* Shared peripheral power rail (e.g. mgkfb-bk7258 GPIO52 powering dual-eye LCD,
 * audio amp, and DVP camera): asserted HIGH on cam_open() so camera startup does
 * not depend on display initialization side effects, and NEVER driven LOW on
 * cam_close() or open rollback to avoid cutting power to active siblings. */
static xiaotai_err_t camera_shared_power_enable(int pin)
{
    if (!pin_is_valid(pin)) return XIAOTAI_OK;
    const gpio_id_t id = (gpio_id_t)pin;
    bk_err_t rc = gpio_dev_unmap(id);
    if (rc == BK_OK) rc = bk_gpio_enable_output(id);
    if (rc == BK_OK) rc = bk_gpio_set_output_high(id);
    return bk_err_to_xiaotai(rc);
}

static xiaotai_err_t camera_assert_reset(int pin)
{
    if (!pin_is_valid(pin)) return XIAOTAI_OK;
    const gpio_id_t id = (gpio_id_t)pin;
    bk_err_t rc = gpio_dev_unmap(id);
    if (rc == BK_OK) rc = bk_gpio_enable_output(id);
    if (rc == BK_OK) rc = bk_gpio_set_output_low(id);
    return bk_err_to_xiaotai(rc);
}

static xiaotai_err_t camera_power(int pin, bool enabled)
{
    if (!pin_is_valid(pin)) return XIAOTAI_OK;
    const gpio_id_t id = (gpio_id_t)pin;
    bk_err_t rc = gpio_dev_unmap(id);
    if (rc == BK_OK) rc = bk_gpio_enable_output(id);
    if (rc == BK_OK) {
        rc = enabled ? bk_gpio_set_output_high(id) : bk_gpio_set_output_low(id);
    }
    if (rc == BK_OK && enabled) xiaotai_delay_ms(BK_CAMERA_POWER_SETTLE_MS);
    return bk_err_to_xiaotai(rc);
}

/* Pull active-low reset_pin LOW and wait >= 20 ms before cutting dedicated
 * sensor power so reset_pin cannot back-power the sensor through ESD diodes.
 * Safely skips reset_pin when invalid (<0 or >=0xFF). */
static void camera_power_off(int reset_pin, int power_pin, int shared_power_pin)
{
    if (pin_is_valid(reset_pin)) {
        (void)camera_assert_reset(reset_pin);
        if (power_pin != shared_power_pin && pin_is_valid(power_pin)) {
            xiaotai_delay_ms(BK_CAMERA_RESET_PRE_POWER_OFF_MS);
        }
    }
    if (power_pin != shared_power_pin) {
        (void)camera_power(power_pin, false);
    }
}

/* Allocate DVP frame buffers from the dedicated 1.37 MiB PSRAM_MEM_SLAB_ENCODE
 * slab (initialized at boot by media_service_init() -> bk_psram_frame_buffer_init()).
 * Every frame allocated here is released via paired frame_buffer_encode_free(). */
static frame_buffer_t *dvp_frame_malloc(image_format_t format, uint32_t size)
{
    (void)format;
    if (size == 0U || size > BK_CAMERA_LIMIT_BYTES) return NULL;
    frame_buffer_t *fb = frame_buffer_encode_malloc(size);
    if (!fb) return NULL;
    fb->size = size;
    fb->length = 0U;
    fb->sequence = 0U;
    fb->timestamp = 0U;
    return fb;
}

static void dvp_frame_free(frame_buffer_t *fb)
{
    if (!fb) return;
    frame_buffer_encode_free(fb);
}

/* Matches bk_avdk_smp 398cab28 ap/include/components/dvp_camera_types.h:137.
 * Error frames (result != 0), format mismatches, empty frames, or frames whose
 * length exceeds allocated capacity are dropped immediately and never delivered. */
static void dvp_frame_complete(image_format_t format, frame_buffer_t *fb, int result)
{
    struct xiaotai_stream *s = s_active_stream;
    if (!s || !fb || s->closing || result != 0 || format != s->img_fmt ||
        fb->frame == NULL || fb->length == 0U || fb->length > fb->size) {
        dvp_frame_free(fb);
        return;
    }
    if (!xiaotai_queue_send(&s->frames, &fb, 0U)) {
        /* Pool full: drop newest frame per chip-interface.md capture contract. */
        dvp_frame_free(fb);
    }
}

static image_format_t map_format(uint32_t format)
{
    switch (format) {
    case XIAOTAI_FORMAT_H264: return IMAGE_H264;
    case XIAOTAI_FORMAT_JPEG: return IMAGE_MJPEG;
    case XIAOTAI_FORMAT_YUYV: return IMAGE_YUV;
    default: return IMAGE_UNKNOW;
    }
}

static xiaotai_err_t cam_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                              uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint >= BK_CAMERA_MAX_ENDPOINTS || !s_endpoints[cfg->endpoint].configured) {
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (cfg->mode != XIAOTAI_CAMERA_CAPTURE) return XIAOTAI_ERR_NOT_SUPPORTED;
    const image_format_t img_fmt = map_format(cfg->format);
    if (img_fmt == IMAGE_UNKNOW) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->width == 0U || cfg->height == 0U || cfg->rate_hz != 0U || cfg->channels != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (cfg->format == XIAOTAI_FORMAT_YUYV && (cfg->width & 1U) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s_active_stream != NULL) return XIAOTAI_ERR_BUSY;

    struct xiaotai_stream *s =
        (struct xiaotai_stream *)xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*s));
    if (!s) return XIAOTAI_ERR_NO_MEM;

    xiaotai_err_t err = xiaotai_mutex_init(&s->lock);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(s);
        return err;
    }
    err = xiaotai_queue_init(&s->frames, BK_CAMERA_QUEUE_DEPTH, sizeof(frame_buffer_t *),
                             XIAOTAI_MEM_INTERNAL);
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_deinit(&s->lock);
        xiaotai_mem_free(s);
        return err;
    }

    const bk_camera_endpoint_t *ep = &s_endpoints[cfg->endpoint];
    const xiaotai_bk_camera_pins_t *pins = &ep->pins;
    s->endpoint = cfg->endpoint;
    s->format = cfg->format;
    s->img_fmt = img_fmt;
    s->width = cfg->width;
    s->height = cfg->height;
    s->sccb_controller = pins->sccb_controller;
    s->reset_pin = pins->reset_pin;
    s->power_pin = pins->power_pin;
    s->shared_power_pin = pins->shared_power_pin;

    const bool is_h264 = (img_fmt == IMAGE_H264);
    const bool is_qvga = (cfg->width == 320U && cfg->height == 240U);
    const frame_fps_t frame_fps = (is_h264 && is_qvga) ? FPS15 : FPS20;
    const uint32_t encode_fps = (is_h264 && is_qvga) ? 15U : 20U;

    if (ep->reserved_ctlr != NULL && img_fmt == ep->reserved_fmt &&
        cfg->width <= ep->reserved_width) {
        s->ctlr = ep->reserved_ctlr;
        s->ctlr_reserved = true;
    } else {
        bk_dvp_ctlr_config_t dvp_cfg;
        fill_dvp_ctlr_config(&dvp_cfg, pins, img_fmt, cfg->width, cfg->height, frame_fps);
        if (bk_camera_dvp_ctlr_new(&s->ctlr, &dvp_cfg) != AVDK_ERR_OK) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        s->ctlr_reserved = false;
    }

    if (is_h264) {
        bk_dvp_frame_config_t frame_cfg = {
            .width = (uint16_t)cfg->width,
            .height = (uint16_t)cfg->height,
            .fps = frame_fps,
        };
        if (bk_camera_ioctl(s->ctlr, (uint32_t)DVP_IOCTL_CMD_SET_FRAME_CONFIG, &frame_cfg) != AVDK_ERR_OK) {
            err = XIAOTAI_ERR_INVALID_ARG;
            goto fail_ctlr;
        }
    }

    /* Hold sensor in hardware reset while ramping power rails so subsequent
     * bk_dvp_open() sees a clean power-on state before releasing reset HIGH. */
    err = camera_assert_reset(s->reset_pin);
    if (err != XIAOTAI_OK) goto fail_ctlr;

    err = camera_shared_power_enable(s->shared_power_pin);
    if (err != XIAOTAI_OK) goto fail_ctlr;

    err = camera_power(s->power_pin, true);
    if (err != XIAOTAI_OK) goto fail_ctlr;
    if (pin_is_valid(s->shared_power_pin) && !pin_is_valid(s->power_pin)) {
        xiaotai_delay_ms(BK_CAMERA_POWER_SETTLE_MS);
    }

    /* Serialize SCCB probe/open with FT6336 touch on the same physical I2C
     * controller (default id=2 / SIM_I2C1, GPIO42/43). Armino's bk_dvp.c calls
     * bk_i2c_init() internally; restore the bus if open fails while touch is active. */
    err = bk_i2c_shared_lock(s->sccb_controller, BK_CAMERA_SCCB_LOCK_TIMEOUT_MS);
    if (err != XIAOTAI_OK) goto fail_power;

    s_active_stream = s;
    const avdk_err_t open_rc = bk_camera_open(s->ctlr);
    if (open_rc != AVDK_ERR_OK) {
        BK_LOGE("bk_cam", "bk_camera_open failed rc=%d %ux%u fmt=%u\n",
                (int)open_rc, (unsigned)s->width, (unsigned)s->height, (unsigned)s->img_fmt);
        s_active_stream = NULL;
        const xiaotai_err_t restore_err = bk_i2c_shared_restore_hw(s->sccb_controller);
        bk_i2c_shared_unlock(s->sccb_controller);
        if (restore_err != XIAOTAI_OK) {
            BK_LOGE("bk_cam", "shared I2C ctrl %u restore failed after open error: %d\n",
                    (unsigned)s->sccb_controller, (int)restore_err);
        }
        err = XIAOTAI_FAIL;
        goto fail_power;
    }
    (void)bk_i2c_shared_camera_acquired(s->sccb_controller);
    s->hw_ref_held = true;
    bk_i2c_shared_unlock(s->sccb_controller);

    if (is_h264) {
        const bk_err_t fps_rc = bk_h264_updata_encode_fps(encode_fps);
        if (fps_rc != BK_OK) {
            BK_LOGW("bk_cam", "H264 timing update to %u fps failed rc=%d\n",
                    (unsigned)encode_fps, (int)fps_rc);
        }
    }

    s->opened = true;
    *alignment = 4U;
    *out = s;
    return XIAOTAI_OK;

fail_power:
    camera_power_off(s->reset_pin, s->power_pin, s->shared_power_pin);
fail_ctlr:
    if (s->ctlr && !s->ctlr_reserved) {
        (void)bk_camera_delete(s->ctlr);
    }
    s->ctlr = NULL;
fail:
    xiaotai_queue_deinit(&s->frames);
    xiaotai_mutex_deinit(&s->lock);
    xiaotai_mem_free(s);
    return err;
}

static xiaotai_err_t cam_acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                                 const uint8_t **data, xiaotai_buffer_t *info, uint32_t timeout_ms)
{
    if (!stream || !loan || !data || !info) return XIAOTAI_ERR_INVALID_ARG;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;

    xiaotai_mutex_lock(&stream->lock, XIAOTAI_WAIT_FOREVER);
    if (!stream->opened || stream->closing) {
        xiaotai_mutex_unlock(&stream->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (stream->loan_slot.in_use) {
        xiaotai_mutex_unlock(&stream->lock);
        return XIAOTAI_ERR_BUSY;
    }
    xiaotai_mutex_unlock(&stream->lock);

    frame_buffer_t *fb = NULL;
    if (!xiaotai_queue_receive(&stream->frames, &fb, timeout_ms) || !fb) {
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (fb->frame == NULL || fb->length == 0U || fb->length > fb->size) {
        dvp_frame_free(fb);
        return XIAOTAI_FAIL;
    }

    xiaotai_mutex_lock(&stream->lock, XIAOTAI_WAIT_FOREVER);
    if (stream->closing || stream->loan_slot.in_use) {
        xiaotai_mutex_unlock(&stream->lock);
        dvp_frame_free(fb);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    stream->loan_slot = (struct xiaotai_loan){
        .stream = stream,
        .frame = fb,
        .in_use = true,
    };
    ++stream->active_loans;
    xiaotai_mutex_unlock(&stream->lock);

    info->capacity = fb->size;
    info->timestamp_us = fb->timestamp != 0U ? (uint64_t)fb->timestamp : (uint64_t)xiaotai_time_us();
    info->bytes = fb->length;
    info->stride = (stream->format == XIAOTAI_FORMAT_YUYV) ? (stream->width * 2U) : 0U;
    info->x = 0U;
    info->y = 0U;
    info->width = stream->width;
    info->height = stream->height;
    *data = fb->frame;
    *loan = &stream->loan_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_release(xiaotai_loan_t *loan)
{
    if (!loan || !loan->stream) return XIAOTAI_ERR_INVALID_ARG;
    struct xiaotai_stream *s = loan->stream;
    xiaotai_mutex_lock(&s->lock, XIAOTAI_WAIT_FOREVER);
    if (!loan->in_use) {
        xiaotai_mutex_unlock(&s->lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    frame_buffer_t *fb = loan->frame;
    loan->frame = NULL;
    loan->in_use = false;
    if (s->active_loans > 0U) --s->active_loans;
    xiaotai_mutex_unlock(&s->lock);

    dvp_frame_free(fb);
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_mutex_lock(&stream->lock, XIAOTAI_WAIT_FOREVER);
    if (stream->active_loans > 0U) {
        xiaotai_mutex_unlock(&stream->lock);
        return XIAOTAI_ERR_BUSY;
    }
    stream->closing = true;
    xiaotai_mutex_unlock(&stream->lock);

    /* Acquire the shared GPIO42/43 I2C mutex across bk_camera_close() SCCB
     * teardown. Per docs/framework/chip-interface.md:57, only a successful
     * close destroys the handle and its lock; any failure (close error or
     * shared I2C bus-restore failure) keeps the handle alive for retry. */
    const xiaotai_err_t lock_err = bk_i2c_shared_lock(stream->sccb_controller, timeout_ms);
    if (lock_err != XIAOTAI_OK) {
        if (!stream->hw_closed) {
            xiaotai_mutex_lock(&stream->lock, XIAOTAI_WAIT_FOREVER);
            stream->closing = false;
            xiaotai_mutex_unlock(&stream->lock);
        }
        return lock_err;
    }

    if (!stream->hw_closed && stream->opened && stream->ctlr) {
        const avdk_err_t close_rc = bk_camera_close(stream->ctlr);
        if (close_rc != AVDK_ERR_OK) {
            BK_LOGE("bk_cam", "bk_camera_close failed rc=%d\n", (int)close_rc);
            bk_i2c_shared_unlock(stream->sccb_controller);
            xiaotai_mutex_lock(&stream->lock, XIAOTAI_WAIT_FOREVER);
            stream->closing = false;
            xiaotai_mutex_unlock(&stream->lock);
            return XIAOTAI_FAIL;
        }
        stream->hw_closed = true;
        stream->opened = false;
    }

    if (stream->hw_ref_held) {
        const xiaotai_err_t release_err = bk_i2c_shared_camera_released(stream->sccb_controller);
        if (release_err != XIAOTAI_OK) {
            BK_LOGE("bk_cam", "shared I2C ctrl %u restore failed on close: %d\n",
                    (unsigned)stream->sccb_controller, (int)release_err);
            bk_i2c_shared_unlock(stream->sccb_controller);
            /* Retain stream, lock, and hw_ref_held intact so caller can safely
             * retry cam_close() without UAF or double-close. */
            return release_err;
        }
        stream->hw_ref_held = false;
    }
    bk_i2c_shared_unlock(stream->sccb_controller);

    stream->opened = false;
    if (s_active_stream == stream) s_active_stream = NULL;
    camera_power_off(stream->reset_pin, stream->power_pin, stream->shared_power_pin);
    if (stream->ctlr) {
        if (!stream->ctlr_reserved) {
            (void)bk_camera_delete(stream->ctlr);
        }
        stream->ctlr = NULL;
    }

    frame_buffer_t *fb = NULL;
    while (xiaotai_queue_receive(&stream->frames, &fb, 0U)) {
        dvp_frame_free(fb);
    }
    xiaotai_queue_deinit(&stream->frames);
    xiaotai_mutex_deinit(&stream->lock);
    xiaotai_mem_free(stream);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_bk_camera_request_keyframe(xiaotai_stream_t *stream)
{
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    if (!stream->opened || !stream->ctlr || stream->format != XIAOTAI_FORMAT_H264) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    return bk_camera_ioctl(stream->ctlr, (uint32_t)DVP_IOCTL_CMD_H264_IDR_RESET, NULL) == AVDK_ERR_OK
               ? XIAOTAI_OK
               : XIAOTAI_FAIL;
}

const xiaotai_stream_ops_t bk_camera_ops = {
    .open = cam_open,
    .acquire = cam_acquire,
    .release = cam_release,
    .submit = NULL,
    .wait = NULL,
    .cancel = NULL,
    .close = cam_close,
};

#ifdef XIAOTAI_BEKEN_HOST_TEST
void xiaotai_bk_camera_test_reset(void)
{
    for (uint32_t i = 0U; i < BK_CAMERA_MAX_ENDPOINTS; ++i) {
        if (s_endpoints[i].reserved_ctlr != NULL) {
            (void)bk_camera_delete(s_endpoints[i].reserved_ctlr);
            s_endpoints[i].reserved_ctlr = NULL;
            s_endpoints[i].reserved_fmt = IMAGE_UNKNOW;
            s_endpoints[i].reserved_width = 0U;
        }
    }
}
#endif
