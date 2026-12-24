// SPDX-License-Identifier: MIT
/* Host unit tests (ASan + UBSan) for L5 hal/beken/ adapters:
 *   - xiaotai_dual_eye_split_rect() geometry & seam boundary cases
 *   - button_gpio_port.c (1-key & 3-key debounce, active polarity, boot-held arming)
 *   - network_wifi_port.c
 *   - beken_sdk_ops.c compiled twice:
 *       1) single-panel ST7789 + FT6336 touch + dual_gpio amp + DVP camera (TEST_DUAL_EYE=0)
 *       2) dual-eye 320x160 GC9D01 + no touch + enable_gpio amp + shared rail + indicators (TEST_DUAL_EYE=1)
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "beken_hooks.h"
#include "dual_eye_split.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/spi.h"

extern const xiaotai_board_ops_t xiaotai_beken_sdk_ops;
extern void xiaotai_beken_sdk_ops_test_reset(void);
extern void xiaotai_beken_button_gpio_test_reset(void);

/* ----------------------------------------------------- fake port backends */

struct xiaotai_gpio {
    uint32_t pin;
    uint32_t mode;
    bool open;
};

struct xiaotai_spi {
    uint32_t controller;
    uint32_t cs;
    bool open;
};

struct xiaotai_i2c {
    uint32_t controller;
    bool open;
};

struct xiaotai_stream {
    uint32_t cap_id;
    uint32_t endpoint;
    uint32_t mode;
    uint32_t width;
    uint32_t height;
    bool open;
};

struct xiaotai_loan {
    struct xiaotai_stream *stream;
    bool active;
};

struct xiaotai_job {
    struct xiaotai_stream *stream;
    xiaotai_err_t result;
    bool active;
};

#define FAKE_MAX_PINS 64U
static struct xiaotai_gpio s_pins[FAKE_MAX_PINS];
static uint32_t s_pin_level[FAKE_MAX_PINS];
static uint32_t s_pin_writes[FAKE_MAX_PINS];
static struct xiaotai_spi s_fake_spi;
static uint32_t s_spi_transfers;
static uint32_t s_spi_bytes;
static struct xiaotai_i2c s_fake_i2c;
static uint32_t s_i2c_transfers;
static bool s_touch_pressed;
static uint16_t s_touch_raw_x = 120U;
static uint16_t s_touch_raw_y = 80U;

static struct xiaotai_stream s_disp_streams[2];
static struct xiaotai_job s_disp_jobs[2];
typedef struct {
    uint32_t submits;
    uint32_t waits;
    uint32_t last_x, last_y, last_w, last_h, last_stride, last_bytes;
    uint16_t first_pixel;
    xiaotai_err_t fail_submit;
} fake_disp_ep_t;
static fake_disp_ep_t s_disp_log[2];
static uint32_t s_dual_panel_inits;
static uint32_t s_keyframe_reqs;

static struct xiaotai_stream s_pcm_cap_stream;
static struct xiaotai_stream s_pcm_play_stream;
static struct xiaotai_loan s_pcm_loan;
static struct xiaotai_job s_pcm_job;
static int16_t s_pcm_cap_buf[320];
static int16_t s_pcm_last_play[320];
static uint32_t s_pcm_play_writes;

static struct xiaotai_stream s_cam_stream;
static struct xiaotai_loan s_cam_loan;
static bool s_cam_has_frame;
static const uint8_t s_cam_idr_frame[] = {0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84};

static xiaotai_err_t fake_gpio_open(uint32_t pin, uint32_t direction, uint32_t initial,
                                    uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    if (!out || pin >= FAKE_MAX_PINS) return XIAOTAI_ERR_INVALID_ARG;
    if (s_pins[pin].open) return XIAOTAI_ERR_BUSY;
    s_pins[pin] = (struct xiaotai_gpio){.pin = pin, .mode = direction, .open = true};
    if (direction == XIAOTAI_GPIO_OUTPUT) {
        s_pin_level[pin] = initial ? 1U : 0U;
        ++s_pin_writes[pin];
    }
    *out = &s_pins[pin];
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_read(xiaotai_gpio_t *pin, uint32_t *level, uint32_t ms)
{
    (void)ms;
    if (!pin || !level || !pin->open) return XIAOTAI_ERR_INVALID_ARG;
    *level = s_pin_level[pin->pin];
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t ms)
{
    (void)ms;
    if (!pin || !pin->open) return XIAOTAI_ERR_INVALID_ARG;
    s_pin_level[pin->pin] = level ? 1U : 0U;
    ++s_pin_writes[pin->pin];
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_subscribe(xiaotai_gpio_t *pin, uint32_t edge, uint32_t mode,
                                         xiaotai_gpio_irq_t cb, void *ctx)
{
    (void)pin;
    (void)edge;
    (void)mode;
    (void)cb;
    (void)ctx;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_unsubscribe(xiaotai_gpio_t *pin, uint32_t ms)
{
    (void)pin;
    (void)ms;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_close(xiaotai_gpio_t *pin)
{
    if (!pin) return XIAOTAI_ERR_INVALID_ARG;
    pin->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_gpio_ops_t s_fake_gpio_ops = {
    .open = fake_gpio_open,
    .read = fake_gpio_read,
    .write = fake_gpio_write,
    .subscribe = fake_gpio_subscribe,
    .unsubscribe = fake_gpio_unsubscribe,
    .close = fake_gpio_close,
};

static xiaotai_err_t fake_spi_open(uint32_t controller, uint32_t cs, uint32_t mode,
                                   uint32_t hz, xiaotai_spi_t **out)
{
    (void)mode;
    (void)hz;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    s_fake_spi = (struct xiaotai_spi){.controller = controller, .cs = cs, .open = true};
    *out = &s_fake_spi;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_spi_transfer(xiaotai_spi_t *bus, const xiaotai_spi_segment_t *segs,
                                       uint32_t count, uint32_t ms)
{
    (void)ms;
    if (!bus || !bus->open || !segs || count == 0U) return XIAOTAI_ERR_INVALID_ARG;
    ++s_spi_transfers;
    for (uint32_t i = 0U; i < count; ++i) s_spi_bytes += segs[i].bytes;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_spi_close(xiaotai_spi_t *bus)
{
    if (bus) bus->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_spi_ops_t s_fake_spi_ops = {
    .open = fake_spi_open,
    .transfer = fake_spi_transfer,
    .close = fake_spi_close,
};

static xiaotai_err_t fake_i2c_open(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)hz;
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    s_fake_i2c = (struct xiaotai_i2c){.controller = controller, .open = true};
    *out = &s_fake_i2c;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_i2c_transfer(xiaotai_i2c_t *bus, uint32_t addr, const uint8_t *tx, uint32_t n,
                                       uint8_t *rx, uint32_t m, uint32_t ms)
{
    (void)ms;
    if (!bus || !bus->open || addr != 0x38U || !tx || n != 1U || !rx) return XIAOTAI_ERR_INVALID_ARG;
    ++s_i2c_transfers;
    const uint8_t reg = tx[0];
    if (reg == 0xA3U && m == 1U) {
        rx[0] = 0x64U;
    } else if (reg == 0xA6U && m == 1U) {
        rx[0] = 0x12U;
    } else if (reg == 0xA8U && m == 1U) {
        rx[0] = 0x11U;
    } else if (reg == 0x00U && m == 1U) {
        rx[0] = 0x00U;
    } else if (reg == 0x02U && m == 13U) {
        memset(rx, 0, 13U);
        if (s_touch_pressed) {
            rx[0] = 1U;
            rx[1] = (uint8_t)((0U << 6) | ((s_touch_raw_x >> 8) & 0x0FU));
            rx[2] = (uint8_t)(s_touch_raw_x & 0xFFU);
            rx[3] = (uint8_t)((0U << 4) | ((s_touch_raw_y >> 8) & 0x0FU));
            rx[4] = (uint8_t)(s_touch_raw_y & 0xFFU);
        }
    } else {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_i2c_close(xiaotai_i2c_t *bus)
{
    if (bus) bus->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t s_fake_i2c_ops = {
    .open = fake_i2c_open,
    .transfer = fake_i2c_transfer,
    .close = fake_i2c_close,
};

static xiaotai_err_t fake_disp_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                    uint32_t *align)
{
    if (!cfg || !out || !align || cfg->endpoint >= 2U) return XIAOTAI_ERR_INVALID_ARG;
    s_disp_streams[cfg->endpoint] = (struct xiaotai_stream){
        .cap_id = XIAOTAI_CHIP_DISPLAY,
        .endpoint = cfg->endpoint,
        .mode = cfg->mode,
        .width = cfg->width,
        .height = cfg->height,
        .open = true,
    };
    *align = 4U;
    *out = &s_disp_streams[cfg->endpoint];
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_disp_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                      const xiaotai_buffer_t *info, const uint8_t *ref,
                                      uint8_t *output, uint32_t cap, xiaotai_job_t **job)
{
    (void)ref;
    (void)output;
    (void)cap;
    if (!stream || !stream->open || !input || !info || !job) return XIAOTAI_ERR_INVALID_ARG;
    fake_disp_ep_t *log = &s_disp_log[stream->endpoint];
    if (log->fail_submit != XIAOTAI_OK) return log->fail_submit;
    ++log->submits;
    log->last_x = info->x;
    log->last_y = info->y;
    log->last_w = info->width;
    log->last_h = info->height;
    log->last_stride = info->stride;
    log->last_bytes = info->bytes;
    memcpy(&log->first_pixel, input, sizeof(uint16_t));
    s_disp_jobs[stream->endpoint] = (struct xiaotai_job){
        .stream = stream,
        .result = XIAOTAI_OK,
        .active = true,
    };
    *job = &s_disp_jobs[stream->endpoint];
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_disp_wait(xiaotai_job_t *job, uint32_t ms, xiaotai_err_t *res,
                                    uint32_t *produced)
{
    (void)ms;
    if (!job || !job->active || !res || !produced) return XIAOTAI_ERR_INVALID_ARG;
    ++s_disp_log[job->stream->endpoint].waits;
    *res = job->result;
    *produced = 0U;
    job->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_disp_close(xiaotai_stream_t *stream, uint32_t ms)
{
    (void)ms;
    if (stream) stream->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_stream_ops_t s_fake_disp_ops = {
    .open = fake_disp_open,
    .submit = fake_disp_submit,
    .wait = fake_disp_wait,
    .close = fake_disp_close,
};

static xiaotai_err_t fake_pcm_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                   uint32_t *align)
{
    struct xiaotai_stream *s = (cfg->mode == XIAOTAI_PCM_CAPTURE) ? &s_pcm_cap_stream : &s_pcm_play_stream;
    *s = (struct xiaotai_stream){.cap_id = XIAOTAI_CHIP_PCM, .mode = cfg->mode, .open = true};
    *align = 4U;
    *out = s;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pcm_acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                                      const uint8_t **data, xiaotai_buffer_t *info, uint32_t ms)
{
    (void)ms;
    s_pcm_loan = (struct xiaotai_loan){.stream = stream, .active = true};
    *loan = &s_pcm_loan;
    *data = (const uint8_t *)s_pcm_cap_buf;
    info->bytes = sizeof(s_pcm_cap_buf);
    info->capacity = sizeof(s_pcm_cap_buf);
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pcm_release(xiaotai_loan_t *loan)
{
    if (loan) loan->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pcm_submit(xiaotai_stream_t *stream, const uint8_t *input,
                                     const xiaotai_buffer_t *info, const uint8_t *ref,
                                     uint8_t *output, uint32_t cap, xiaotai_job_t **job)
{
    (void)ref;
    (void)output;
    (void)cap;
    const size_t n = info->bytes < sizeof(s_pcm_last_play) ? info->bytes : sizeof(s_pcm_last_play);
    memcpy(s_pcm_last_play, input, n);
    ++s_pcm_play_writes;
    s_pcm_job = (struct xiaotai_job){.stream = stream, .result = XIAOTAI_OK, .active = true};
    *job = &s_pcm_job;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pcm_wait(xiaotai_job_t *job, uint32_t ms, xiaotai_err_t *res,
                                   uint32_t *produced)
{
    (void)ms;
    job->active = false;
    *res = job->result;
    *produced = 0U;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_pcm_close(xiaotai_stream_t *stream, uint32_t ms)
{
    (void)ms;
    if (stream) stream->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_stream_ops_t s_fake_pcm_ops = {
    .open = fake_pcm_open,
    .acquire = fake_pcm_acquire,
    .release = fake_pcm_release,
    .submit = fake_pcm_submit,
    .wait = fake_pcm_wait,
    .close = fake_pcm_close,
};

static xiaotai_err_t fake_cam_open(const xiaotai_stream_config_t *cfg, xiaotai_stream_t **out,
                                   uint32_t *align)
{
    s_cam_stream = (struct xiaotai_stream){
        .cap_id = XIAOTAI_CHIP_CAMERA,
        .width = cfg->width,
        .height = cfg->height,
        .open = true,
    };
    *align = 4U;
    *out = &s_cam_stream;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_cam_acquire(xiaotai_stream_t *stream, xiaotai_loan_t **loan,
                                      const uint8_t **data, xiaotai_buffer_t *info, uint32_t ms)
{
    (void)ms;
    if (!s_cam_has_frame) return XIAOTAI_ERR_TIMEOUT;
    s_cam_loan = (struct xiaotai_loan){.stream = stream, .active = true};
    *loan = &s_cam_loan;
    *data = s_cam_idr_frame;
    info->bytes = sizeof(s_cam_idr_frame);
    info->capacity = sizeof(s_cam_idr_frame);
    info->width = stream->width;
    info->height = stream->height;
    info->timestamp_us = 123456U;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_cam_release(xiaotai_loan_t *loan)
{
    if (loan) loan->active = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_cam_close(xiaotai_stream_t *stream, uint32_t ms)
{
    (void)ms;
    if (stream) stream->open = false;
    return XIAOTAI_OK;
}

static const xiaotai_stream_ops_t s_fake_cam_ops = {
    .open = fake_cam_open,
    .acquire = fake_cam_acquire,
    .release = fake_cam_release,
    .close = fake_cam_close,
};

const xiaotai_chip_cap_t *xiaotai_beken_chip_query(uint32_t id)
{
    static const xiaotai_chip_cap_t caps[] = {
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_GPIO, 1, 0, 0, XIAOTAI_GPIO_TASK, 0U,
         sizeof(s_fake_gpio_ops), &s_fake_gpio_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_SPI, 1, 0, 0, 0U, 4096U,
         sizeof(s_fake_spi_ops), &s_fake_spi_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_I2C, 1, 0, 0, 0U, 256U,
         sizeof(s_fake_i2c_ops), &s_fake_i2c_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_DISPLAY, 1, 0, 0, XIAOTAI_DISPLAY_REGION, 320U * 240U * 2U,
         sizeof(s_fake_disp_ops), &s_fake_disp_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_PCM, 1, 0, 0, XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK,
         8192U, sizeof(s_fake_pcm_ops), &s_fake_pcm_ops},
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_CAMERA, 1, 0, 0, XIAOTAI_CAMERA_CAPTURE, 256U * 1024U,
         sizeof(s_fake_cam_ops), &s_fake_cam_ops},
    };
    for (size_t i = 0U; i < sizeof(caps) / sizeof(caps[0]); ++i) {
        if (caps[i].id == id) return &caps[i];
    }
    return NULL;
}

xiaotai_err_t xiaotai_beken_dual_eye_panel_init(uint32_t left_bus, int left_reset, int left_dc,
                                                uint32_t right_bus, int right_reset, int right_dc)
{
    assert(left_bus != right_bus);
    assert(left_reset >= 0 && left_dc >= 0 && right_reset >= 0 && right_dc >= 0);
    ++s_dual_panel_inits;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_beken_camera_request_keyframe(xiaotai_stream_t *stream)
{
    assert(stream == &s_cam_stream);
    ++s_keyframe_reqs;
    return XIAOTAI_OK;
}

static void reset_fakes(void)
{
    xiaotai_beken_sdk_ops_test_reset();
    xiaotai_beken_button_gpio_test_reset();
    memset(s_pins, 0, sizeof(s_pins));
    memset(s_pin_level, 0, sizeof(s_pin_level));
    memset(s_pin_writes, 0, sizeof(s_pin_writes));
    memset(&s_fake_spi, 0, sizeof(s_fake_spi));
    s_spi_transfers = 0U;
    s_spi_bytes = 0U;
    memset(&s_fake_i2c, 0, sizeof(s_fake_i2c));
    s_i2c_transfers = 0U;
    s_touch_pressed = false;
    memset(s_disp_streams, 0, sizeof(s_disp_streams));
    memset(s_disp_jobs, 0, sizeof(s_disp_jobs));
    memset(s_disp_log, 0, sizeof(s_disp_log));
    s_dual_panel_inits = 0U;
    s_keyframe_reqs = 0U;
    memset(&s_pcm_cap_stream, 0, sizeof(s_pcm_cap_stream));
    memset(&s_pcm_play_stream, 0, sizeof(s_pcm_play_stream));
    s_pcm_play_writes = 0U;
    memset(&s_cam_stream, 0, sizeof(s_cam_stream));
    s_cam_has_frame = false;
}

/* ----------------------------------------------------- unit test cases */

static void test_dual_eye_split(void)
{
    xiaotai_dual_eye_split_t s;

    /* Left-only region */
    const xiaotai_rect_t left_only = {.x = 10U, .y = 20U, .width = 50U, .height = 10U};
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &left_only, &s) == XIAOTAI_OK);
    assert(s.left.active && !s.right.active);
    assert(s.left.local_x == 10U && s.left.local_y == 20U && s.left.width == 50U && s.left.height == 10U);
    assert(s.left.src_x_offset_px == 0U && s.src_stride_bytes == 100U);

    /* Right-only region */
    const xiaotai_rect_t right_only = {.x = 160U, .y = 0U, .width = 160U, .height = 160U};
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &right_only, &s) == XIAOTAI_OK);
    assert(!s.left.active && s.right.active);
    assert(s.right.local_x == 0U && s.right.local_y == 0U && s.right.width == 160U && s.right.height == 160U);
    assert(s.right.src_x_offset_px == 0U && s.src_stride_bytes == 320U);

    /* Seam-crossing region (1 px on each side: x=159, w=2) */
    const xiaotai_rect_t seam = {.x = 159U, .y = 5U, .width = 2U, .height = 4U};
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &seam, &s) == XIAOTAI_OK);
    assert(s.left.active && s.right.active);
    assert(s.left.local_x == 159U && s.left.width == 1U && s.left.src_x_offset_px == 0U);
    assert(s.right.local_x == 0U && s.right.width == 1U && s.right.src_x_offset_px == 1U);
    assert(s.src_stride_bytes == 4U);

    /* Full 320x160 frame */
    const xiaotai_rect_t full = {.x = 0U, .y = 0U, .width = 320U, .height = 160U};
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &full, &s) == XIAOTAI_OK);
    assert(s.left.active && s.right.active);
    assert(s.left.local_x == 0U && s.left.width == 160U && s.left.src_x_offset_px == 0U);
    assert(s.right.local_x == 0U && s.right.width == 160U && s.right.src_x_offset_px == 160U);
    assert(s.src_stride_bytes == 640U);

    /* Invalid rectangles */
    const xiaotai_rect_t oob_x = {.x = 300U, .y = 0U, .width = 21U, .height = 10U};
    const xiaotai_rect_t oob_y = {.x = 0U, .y = 155U, .width = 10U, .height = 6U};
    const xiaotai_rect_t zero_w = {.x = 0U, .y = 0U, .width = 0U, .height = 10U};
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &oob_x, &s) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &oob_y, &s) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_dual_eye_split_rect(160U, 160U, &zero_w, &s) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_dual_eye_split_rect(0U, 160U, &full, &s) == XIAOTAI_ERR_INVALID_ARG);
}

static void test_buttons_and_wifi(void)
{
    reset_fakes();
    s_pin_level[12] = 1U; /* released (active-low) */
    s_pin_level[13] = 0U; /* held at boot (must arm only after release) */
    s_pin_level[8] = 1U;

    const xiaotai_button_gpio_config_t cfgs[3] = {
        {.role = "main", .pin = 12, .active_low = true, .pullup = true, .debounce_ms = 20U},
        {.role = "volume_up", .pin = 13, .active_low = true, .pullup = true, .debounce_ms = 20U},
        {.role = "volume_down", .pin = 8, .active_low = true, .pullup = true, .debounce_ms = 20U},
    };
    const xiaotai_input_t *btns[3] = {NULL};
    for (int i = 0; i < 3; ++i) {
        assert(xiaotai_button_gpio_create(&cfgs[i], &btns[i]) == XIAOTAI_OK);
        assert(btns[i] != NULL);
        assert(btns[i]->open(btns[i]->self) == XIAOTAI_OK);
    }

    /* Press main button and hold through debounce (1st latches candidate, 2nd=10ms, 3rd=20ms) */
    s_pin_level[12] = 0U;
    assert(btns[0]->poll(btns[0]->self) == 0U);
    assert(btns[0]->poll(btns[0]->self) == 0U);
    assert(btns[0]->poll(btns[0]->self) == XIAOTAI_INPUT_PRESSED);
    s_pin_level[12] = 1U;
    assert(btns[0]->poll(btns[0]->self) == 0U);
    assert(btns[0]->poll(btns[0]->self) == 0U);
    assert(btns[0]->poll(btns[0]->self) == XIAOTAI_INPUT_RELEASED);

    /* Boot-held volume_up: releasing arms it without emitting RELEASED */
    s_pin_level[13] = 1U;
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == 0U);
    /* Subsequent press emits PRESSED */
    s_pin_level[13] = 0U;
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == XIAOTAI_INPUT_PRESSED);

    const xiaotai_network_wifi_config_t wcfg = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    };
    const xiaotai_network_t *net = NULL;
    assert(xiaotai_network_wifi_create(&wcfg, &net) == XIAOTAI_OK);
    assert(net && net->desc.kind == XIAOTAI_NETWORK_WIFI);
    assert(net->desc.provisioning == (XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL));
}

static void test_sdk_ops_common_audio_and_camera(void)
{
    const xiaotai_board_ops_t *ops = &xiaotai_beken_sdk_ops;
    assert(ops->init(ops->ctx) == XIAOTAI_OK);

    const xiaotai_audio_input_t *ain = ops->audio_input(ops->ctx, 0U);
    const xiaotai_audio_output_t *aout = ops->audio_output(ops->ctx, 0U);
    assert(ain && aout);
    assert(ops->audio_input(ops->ctx, 1U) == NULL);

    assert(ain->open(ain->self) == XIAOTAI_OK);
    s_pcm_cap_buf[0] = 1234;
    int16_t rx[320] = {0};
    size_t got = 0U;
    assert(ain->read(ain->self, rx, sizeof(rx), &got) == XIAOTAI_OK);
    assert(got == sizeof(rx) && rx[0] == 1234);
    assert(ain->close(ain->self) == XIAOTAI_OK);

    assert(aout->open(aout->self) == XIAOTAI_OK);
    assert(aout->set_enabled(aout->self, true) == XIAOTAI_OK);
    assert(aout->set_volume(aout->self, 50U) == XIAOTAI_OK);
    int16_t tx[320];
    for (size_t i = 0U; i < 320U; ++i) tx[i] = 1000;
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    assert(s_pcm_play_writes == 1U && s_pcm_last_play[0] == 500);
    assert(aout->set_muted(aout->self, true) == XIAOTAI_OK);
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    assert(s_pcm_last_play[0] == 0);
    assert(aout->close(aout->self) == XIAOTAI_OK);

    const xiaotai_camera_t *cam = ops->camera(ops->ctx, 0U);
    assert(cam != NULL);
    assert((cam->desc.formats & XIAOTAI_CAMERA_H264) != 0U);
    assert(cam->set_power(cam->self, true) == XIAOTAI_OK);
    const xiaotai_camera_mode_t mode = {.width = 640U, .height = 480U, .format = XIAOTAI_CAMERA_H264, .fps = 20U};
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    xiaotai_camera_frame_t frame = {0};
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_NOT_FOUND);
    s_cam_has_frame = true;
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(s_cam_idr_frame) && frame.key);
    assert(cam->close(cam->self) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->request_keyframe(cam->self) == XIAOTAI_OK && s_keyframe_reqs == 1U);
    assert(cam->close(cam->self) == XIAOTAI_OK);
}

#if !TEST_DUAL_EYE
static void test_single_panel_and_touch(void)
{
    reset_fakes();
    test_sdk_ops_common_audio_and_camera();

    const xiaotai_board_ops_t *ops = &xiaotai_beken_sdk_ops;
    const xiaotai_display_t *disp = ops->display(ops->ctx, 0U);
    assert(disp != NULL);
    assert(disp->desc.width == 320U && disp->desc.height == 240U);
    assert(!disp->desc.touch && disp->read_touch == NULL);
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_spi_transfers > 0U);
    assert(s_pin_level[22] == 1U && s_pin_level[13] == 1U);
    assert(s_pin_level[25] == 1U); /* active-low backlight still off until frame_ready */

    uint16_t pixels[320 * 2];
    memset(pixels, 0xAA, sizeof(pixels));
    const xiaotai_rect_t rect = {.x = 0U, .y = 0U, .width = 320U, .height = 2U};
    assert(disp->present(disp->self, &rect, pixels) == XIAOTAI_OK);
    assert(disp->set_backlight(disp->self, 100U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 0U); /* active-low backlight on */
    assert(disp->set_backlight(disp->self, 0U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 1U);

    /* Independent FT6336 touch */
    const xiaotai_touch_t *touch = ops->touch(ops->ctx, 0U);
    assert(touch != NULL);
    assert(touch->desc.width == 320U && touch->desc.height == 240U);
    assert(touch->open(touch->self) == XIAOTAI_OK);
    assert(s_fake_i2c.controller == 2U);

    s_touch_pressed = true;
    s_touch_raw_x = 0U;
    s_touch_raw_y = 10U;
    xiaotai_touch_point_t pt = {0};
    size_t count = 0U;
    assert(touch->read(touch->self, &pt, 1U, &count) == XIAOTAI_OK);
    assert(count == 1U && pt.x == 10U && pt.y == 239U);
    assert(touch->close(touch->self) == XIAOTAI_OK);
}
#else
static void test_dual_eye_no_touch_and_indicators(void)
{
    reset_fakes();
    test_sdk_ops_common_audio_and_camera();

    const xiaotai_board_ops_t *ops = &xiaotai_beken_sdk_ops;
    assert(ops->touch == NULL);
    /* Shared rail GPIO52 must stay asserted even after audio_out close */
    assert(s_pin_level[52] == 1U);

    const xiaotai_display_t *disp = ops->display(ops->ctx, 0U);
    assert(disp != NULL);
    assert(disp->desc.width == 320U && disp->desc.height == 160U);
    assert(!disp->desc.touch);
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_dual_panel_inits == 1U);
    assert(s_pin_level[25] == 0U); /* active-high backlight off after open */

    /* Cross-seam present: x=100..219 (width 120) -> left 100..159 (w=60), right 0..59 (w=60) */
    uint16_t buf[120 * 4];
    for (uint32_t i = 0U; i < 120U * 4U; ++i) buf[i] = (uint16_t)(0x1000U + i);
    const xiaotai_rect_t cross = {.x = 100U, .y = 10U, .width = 120U, .height = 4U};
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_OK);
    assert(s_disp_log[0].submits == 1U && s_disp_log[0].waits == 1U);
    assert(s_disp_log[1].submits == 1U && s_disp_log[1].waits == 1U);
    assert(s_disp_log[0].last_x == 100U && s_disp_log[0].last_y == 10U &&
           s_disp_log[0].last_w == 60U && s_disp_log[0].last_h == 4U &&
           s_disp_log[0].last_stride == 240U && s_disp_log[0].first_pixel == buf[0]);
    assert(s_disp_log[1].last_x == 0U && s_disp_log[1].last_y == 10U &&
           s_disp_log[1].last_w == 60U && s_disp_log[1].last_h == 4U &&
           s_disp_log[1].last_stride == 240U && s_disp_log[1].first_pixel == buf[60]);

    /* Sibling failure still drains the accepted left transfer */
    s_disp_log[1].fail_submit = XIAOTAI_FAIL;
    assert(disp->present(disp->self, &cross, buf) == XIAOTAI_FAIL);
    assert(s_disp_log[0].submits == 2U && s_disp_log[0].waits == 2U);
    s_disp_log[1].fail_submit = XIAOTAI_OK;

    assert(disp->set_backlight(disp->self, 100U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 1U);

    /* Dual-color indicators on GPIO40/41 */
    const xiaotai_output_t *led = ops->output(ops->ctx, 0U);
    assert(led != NULL && ops->output(ops->ctx, 1U) == NULL);
    assert(led->set(led->self, 255U, 0U, 0U) == XIAOTAI_OK);
    assert(s_pin_level[40] == 1U && s_pin_level[41] == 0U);
    assert(led->set(led->self, 0U, 128U, 0U) == XIAOTAI_OK);
    assert(s_pin_level[40] == 0U && s_pin_level[41] == 1U);
}
#endif

int main(void)
{
    test_dual_eye_split();
    test_buttons_and_wifi();
#if !TEST_DUAL_EYE
    test_single_panel_and_touch();
#else
    test_dual_eye_no_touch_and_indicators();
#endif
    reset_fakes();
    printf("PASS hal_beken_%s\n", TEST_DUAL_EYE ? "dual_eye" : "single_touch");
    return 0;
}
