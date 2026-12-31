// SPDX-License-Identifier: MIT
/* Host unit tests (ASan + UBSan) for L5 hal/beken/ adapters:
 *   - xiaotai_dual_eye_split_rect() geometry & seam boundary cases
 *   - hal/adapters/button_gpio.c (1-key & 3-key debounce, active polarity, GPIO 1.1 pull_up/no_pull, rollback, boot-held arming)
 *   - hal/adapters/network_wifi.c (provisioning + explicit store!=NULL rejection when KV_RO absent)
 *   - beken_sdk_ops.c compiled twice:
 *       1) single-panel ST7789 (large >4092 B present, backlight off->on) + FT6336 touch + dual_gpio amp + DVP camera
 *       2) dual-eye 320x160 GC9D01 (backlight off->on, seam split) + no touch + enable_gpio amp + shared rail + indicators
 *   - audio short-read accumulation (1280 B from 2x640 B, short-read timeout rejection, 320 B stash)
 *   - camera FIFO stale-frame drain, 32-bit->64-bit monotonic timestamp wraparound,
 *     wrong-frame release UAF guard, and strict H.264 IDR (type 5) vs SPS (type 7) detection.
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
#include "xiaotai_mem_host.h"

extern const xiaotai_board_ops_t xiaotai_beken_sdk_ops;
extern void xiaotai_beken_sdk_ops_test_reset(void);
extern void xiaotai_beken_sdk_ops_test_set_time_fn(int64_t (*fn)(void));
extern void xiaotai_button_gpio_test_reset(void);
extern void xiaotai_button_gpio_test_set_query(xiaotai_chip_query_t fn);
extern void xiaotai_network_wifi_test_set_query(xiaotai_chip_query_t fn);
extern void xiaotai_network_wifi_test_destroy(const xiaotai_network_t *network);

static int64_t s_fake_time_us = 0;
static int64_t fake_time_us(void) { return s_fake_time_us; }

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
static uint32_t s_pin_pull_calls[FAKE_MAX_PINS];
static uint32_t s_pin_pull_mode[FAKE_MAX_PINS];
static int s_pull_fail_pin = -1;

static struct xiaotai_spi s_fake_spi;
static uint32_t s_spi_transfers;
static uint32_t s_spi_bytes;
static uint32_t s_spi_max_seg_bytes;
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

/* PCM capture fake queue (supports scripted 640-byte chunks and short-read timeouts) */
#define FAKE_PCM_QUEUE_MAX 64U
typedef struct {
    int16_t samples[320];
    uint32_t bytes;
} fake_pcm_chunk_t;
static struct xiaotai_stream s_pcm_cap_stream;
static struct xiaotai_stream s_pcm_play_stream;
static struct xiaotai_loan s_pcm_loan;
static struct xiaotai_job s_pcm_job;
static fake_pcm_chunk_t s_pcm_queue[FAKE_PCM_QUEUE_MAX];
static uint32_t s_pcm_q_head;
static uint32_t s_pcm_q_tail;
static int16_t s_pcm_last_play[320];
static uint32_t s_pcm_play_writes;

/* Camera fake FIFO queue (enforces single active loan like port/beken/camera.c) */
#define FAKE_CAM_QUEUE_MAX 32U
typedef struct {
    const uint8_t *data;
    uint32_t bytes;
    uint64_t timestamp_us;
} fake_cam_item_t;
static struct xiaotai_stream s_cam_stream;
static struct xiaotai_loan s_cam_loan;
static fake_cam_item_t s_cam_queue[FAKE_CAM_QUEUE_MAX];
static uint32_t s_cam_q_head;
static uint32_t s_cam_q_tail;
static uint32_t s_cam_releases;
static uint32_t s_cam_open_calls;
static uint32_t s_cam_close_calls;
static xiaotai_err_t s_cam_close_next_err = XIAOTAI_OK;

static void push_pcm_chunk(int16_t fill_sample, uint32_t bytes)
{
    assert(s_pcm_q_tail < FAKE_PCM_QUEUE_MAX);
    assert(bytes <= sizeof(s_pcm_queue[0].samples));
    fake_pcm_chunk_t *c = &s_pcm_queue[s_pcm_q_tail++];
    for (size_t i = 0U; i < 320U; ++i) c->samples[i] = fill_sample;
    c->bytes = bytes;
}

static void push_cam_frame(const uint8_t *data, uint32_t bytes, uint64_t ts_us)
{
    assert(s_cam_q_tail < FAKE_CAM_QUEUE_MAX);
    s_cam_queue[s_cam_q_tail++] = (fake_cam_item_t){
        .data = data,
        .bytes = bytes,
        .timestamp_us = ts_us,
    };
}

static xiaotai_err_t fake_gpio_open(uint32_t pin, uint32_t direction, uint32_t initial,
                                    uint32_t timeout_ms, xiaotai_gpio_t **out)
{
    (void)timeout_ms;
    if (!out || pin >= FAKE_MAX_PINS) return XIAOTAI_ERR_INVALID_ARG;
    if (s_pins[pin].open) return XIAOTAI_ERR_BUSY;
    if ((direction == XIAOTAI_GPIO_INPUT_PULL_UP || direction == XIAOTAI_GPIO_INPUT_NO_PULL ||
         direction == XIAOTAI_GPIO_INPUT_PULL_DOWN) &&
        (int)pin == s_pull_fail_pin) {
        return XIAOTAI_FAIL;
    }
    s_pins[pin] = (struct xiaotai_gpio){.pin = pin, .mode = direction, .open = true};
    if (direction == XIAOTAI_GPIO_OUTPUT) {
        s_pin_level[pin] = initial ? 1U : 0U;
        ++s_pin_writes[pin];
    } else if (direction == XIAOTAI_GPIO_INPUT_PULL_UP || direction == XIAOTAI_GPIO_INPUT_NO_PULL ||
               direction == XIAOTAI_GPIO_INPUT_PULL_DOWN) {
        ++s_pin_pull_calls[pin];
        s_pin_pull_mode[pin] = direction;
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
    (void)pin; (void)edge; (void)mode; (void)cb; (void)ctx;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_gpio_unsubscribe(xiaotai_gpio_t *pin, uint32_t ms)
{
    (void)pin; (void)ms;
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
    (void)mode; (void)hz;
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
    for (uint32_t i = 0U; i < count; ++i) {
        s_spi_bytes += segs[i].bytes;
        if (segs[i].bytes > s_spi_max_seg_bytes) s_spi_max_seg_bytes = segs[i].bytes;
    }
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
    (void)ref; (void)output; (void)cap;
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
    if (s_pcm_q_head >= s_pcm_q_tail) return XIAOTAI_ERR_TIMEOUT;
    assert(!s_pcm_loan.active);
    const fake_pcm_chunk_t *c = &s_pcm_queue[s_pcm_q_head++];
    s_pcm_loan = (struct xiaotai_loan){.stream = stream, .active = true};
    *loan = &s_pcm_loan;
    *data = (const uint8_t *)c->samples;
    info->bytes = c->bytes;
    info->capacity = sizeof(c->samples);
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
    (void)ref; (void)output; (void)cap;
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

static unsigned capture_close_timeouts;
static xiaotai_err_t fake_pcm_close(xiaotai_stream_t *stream, uint32_t ms)
{
    (void)ms;
    if (stream == &s_pcm_cap_stream && capture_close_timeouts) {
        --capture_close_timeouts;
        return XIAOTAI_ERR_TIMEOUT;
    }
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
    ++s_cam_open_calls;
    s_cam_q_head = 0U;
    s_cam_q_tail = 0U;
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
    if (s_cam_loan.active) return XIAOTAI_ERR_BUSY;
    if (s_cam_q_head >= s_cam_q_tail) return XIAOTAI_ERR_TIMEOUT;
    const fake_cam_item_t *item = &s_cam_queue[s_cam_q_head++];
    s_cam_loan = (struct xiaotai_loan){.stream = stream, .active = true};
    *loan = &s_cam_loan;
    *data = item->data;
    info->bytes = item->bytes;
    info->capacity = item->bytes;
    info->width = stream->width;
    info->height = stream->height;
    info->timestamp_us = item->timestamp_us;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_cam_release(xiaotai_loan_t *loan)
{
    if (!loan || !loan->active) return XIAOTAI_ERR_INVALID_STATE;
    loan->active = false;
    ++s_cam_releases;
    return XIAOTAI_OK;
}

static xiaotai_err_t fake_cam_close(xiaotai_stream_t *stream, uint32_t ms)
{
    (void)ms;
    ++s_cam_close_calls;
    if (s_cam_close_next_err != XIAOTAI_OK) {
        const xiaotai_err_t err = s_cam_close_next_err;
        s_cam_close_next_err = XIAOTAI_OK;
        return err;
    }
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
        {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_GPIO, 1, 1, 0, XIAOTAI_GPIO_TASK | XIAOTAI_GPIO_PULL, 0U,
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
    xiaotai_button_gpio_test_reset();
    xiaotai_button_gpio_test_set_query(xiaotai_beken_chip_query);
    xiaotai_network_wifi_test_set_query(xiaotai_beken_chip_query);
    memset(s_pins, 0, sizeof(s_pins));
    memset(s_pin_level, 0, sizeof(s_pin_level));
    memset(s_pin_writes, 0, sizeof(s_pin_writes));
    memset(s_pin_pull_calls, 0, sizeof(s_pin_pull_calls));
    memset(s_pin_pull_mode, 0, sizeof(s_pin_pull_mode));
    s_pull_fail_pin = -1;
    memset(&s_fake_spi, 0, sizeof(s_fake_spi));
    s_spi_transfers = 0U;
    s_spi_bytes = 0U;
    s_spi_max_seg_bytes = 0U;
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
    memset(&s_pcm_loan, 0, sizeof(s_pcm_loan));
    s_pcm_q_head = 0U;
    s_pcm_q_tail = 0U;
    s_pcm_play_writes = 0U;
    memset(&s_cam_stream, 0, sizeof(s_cam_stream));
    memset(&s_cam_loan, 0, sizeof(s_cam_loan));
    s_cam_q_head = 0U;
    s_cam_q_tail = 0U;
    s_cam_releases = 0U;
    s_cam_open_calls = 0U;
    s_cam_close_calls = 0U;
    s_cam_close_next_err = XIAOTAI_OK;
    s_fake_time_us = 0;
    xiaotai_beken_sdk_ops_test_set_time_fn(NULL);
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
    s_pin_level[8] = 0U;  /* active-high, pullup=false */

    const xiaotai_button_gpio_config_t cfgs[3] = {
        {.role = "main", .pin = 12, .active_low = true, .pullup = true, .debounce_ms = 20U},
        {.role = "volume_up", .pin = 13, .active_low = true, .pullup = true, .debounce_ms = 20U},
        {.role = "volume_down", .pin = 8, .active_low = false, .pullup = false, .debounce_ms = 20U},
    };
    const xiaotai_input_t *btns[3] = {NULL};
    for (int i = 0; i < 3; ++i) {
        assert(xiaotai_button_gpio_create(&cfgs[i], &btns[i]) == XIAOTAI_OK);
        assert(btns[i] != NULL);
        assert(btns[i]->open(btns[i]->self) == XIAOTAI_OK);
    }

    /* P1 #6: pullup=true vs pullup=false MUST be applied via GPIO 1.1 direction! */
    assert(s_pin_pull_calls[12] == 1U && s_pin_pull_mode[12] == XIAOTAI_GPIO_INPUT_PULL_UP);
    assert(s_pin_pull_calls[13] == 1U && s_pin_pull_mode[13] == XIAOTAI_GPIO_INPUT_PULL_UP);
    assert(s_pin_pull_calls[8] == 1U && s_pin_pull_mode[8] == XIAOTAI_GPIO_INPUT_NO_PULL);

    /* Pull setup failure must close the opened GPIO handle (rollback). */
    s_pull_fail_pin = 14;
    const xiaotai_button_gpio_config_t bad_pull = {
        .role = "aux", .pin = 14, .active_low = true, .pullup = true, .debounce_ms = 20U,
    };
    const xiaotai_input_t *bad_btn = NULL;
    assert(xiaotai_button_gpio_create(&bad_pull, &bad_btn) == XIAOTAI_FAIL);
    assert(bad_btn == NULL && !s_pins[14].open);
    s_pull_fail_pin = -1;

    /* Press main button and hold through debounce */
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
    s_pin_level[13] = 0U;
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == 0U);
    assert(btns[1]->poll(btns[1]->self) == XIAOTAI_INPUT_PRESSED);

    /* P2 #10: network_wifi accepts store==NULL and explicitly rejects store!=NULL */
    const xiaotai_network_wifi_config_t wcfg = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    };
    const xiaotai_network_t *net = NULL;
    assert(xiaotai_network_wifi_create(&wcfg, &net) == XIAOTAI_OK);
    assert(net && net->desc.kind == XIAOTAI_NETWORK_WIFI);
    assert(net->desc.provisioning == (XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL));
    xiaotai_network_wifi_test_destroy(net);
    net = NULL;

    const xiaotai_network_wifi_config_t wcfg_store = {
        .provisioning = XIAOTAI_PROVISION_PORTAL,
        .store = "launcher",
        .space = "wifi",
        .ssid_key = "ssid",
        .password_key = "pass",
    };
    const xiaotai_network_t *net_bad = NULL;
    assert(xiaotai_network_wifi_create(&wcfg_store, &net_bad) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(net_bad == NULL);
}

static void test_sdk_ops_common_audio_and_camera(void)
{
    const xiaotai_board_ops_t *ops = &xiaotai_beken_sdk_ops;
    assert(ops->init(ops->ctx) == XIAOTAI_OK);

    const xiaotai_audio_input_t *ain = ops->audio_input(ops->ctx, 0U);
    const xiaotai_audio_output_t *aout = ops->audio_output(ops->ctx, 0U);
    assert(ain && aout);
    /* Playback supplies a software reference, but does not keep the ADC running. */
    assert(!ain->info.group && !aout->info.group && ain->info.settle_ms == 20U);
    assert(ops->audio_input(ops->ctx, 1U) == NULL);

    /* 2-channel capture descriptor: {MIC, REFERENCE} for Armino AEC loopback. */
    assert(ain->desc.channels == 2U);
    assert(ain->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(ain->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);

    /* 1) Empty reference ring: 1280 B stereo request (320 frames) reads 640 B mono mic
     *    and interleaves [mic, 0]. A 2560 B stereo request accumulates two 640 B mono blocks. */
    xiaotai_mem_host_ledger_start();
    assert(ain->open(ain->self) == XIAOTAI_OK);
    {
        /* Verify six reference blocks plus two staging blocks (5120 B) and capture stash (2048 B)
         * both reside in XIAOTAI_MEM_BULK (PSRAM), keeping internal SRAM free. */
        xiaotai_mem_host_ledger_entry_t entries[128];
        size_t entry_count = 0U;
        assert(xiaotai_mem_host_ledger_snapshot(entries, 128U, &entry_count));
        bool saw_ref_bulk = false;
        bool saw_stash_bulk = false;
        for (size_t i = 0U; i < entry_count; ++i) {
            if (!entries[i].task && entries[i].kind == XIAOTAI_MEM_BULK) {
                if (entries[i].bytes == 8U * 320U * sizeof(int16_t)) saw_ref_bulk = true;
                if (entries[i].bytes == 2048U) saw_stash_bulk = true;
            }
        }
        assert(saw_ref_bulk);
        assert(saw_stash_bulk);
    }
    push_pcm_chunk(1111, 640U);
    push_pcm_chunk(2222, 640U);
    int16_t rx2560[1280] = {0};
    size_t got = 0U;
    assert(ain->read(ain->self, rx2560, sizeof(rx2560), &got) == XIAOTAI_OK);
    assert(got == sizeof(rx2560));
    assert(rx2560[0] == 1111 && rx2560[1] == 0 && rx2560[638] == 1111 && rx2560[639] == 0);
    assert(rx2560[640] == 2222 && rx2560[641] == 0 && rx2560[1278] == 2222 && rx2560[1279] == 0);

    /* 2) 2560 B stereo request when only ONE 640 B mono block arrives before timeout ->
     *    MUST NOT silently return XIAOTAI_OK with partial data! */
    push_pcm_chunk(3333, 640U);
    got = 999U;
    assert(ain->read(ain->self, rx2560, sizeof(rx2560), &got) == XIAOTAI_ERR_TIMEOUT);
    assert(got == 0U);

    /* 3) Sub-block 640 B stereo reads (160 frames = 320 B mono) split a single 640 B mono block via stash. */
    push_pcm_chunk(4444, 640U);
    int16_t rx640[320] = {0};
    assert(ain->read(ain->self, rx640, sizeof(rx640), &got) == XIAOTAI_OK && got == sizeof(rx640));
    assert(rx640[0] == 4444 && rx640[1] == 0 && rx640[318] == 4444 && rx640[319] == 0);
    assert(ain->read(ain->self, rx640, sizeof(rx640), &got) == XIAOTAI_OK && got == sizeof(rx640));
    assert(rx640[0] == 4444 && rx640[1] == 0 && rx640[318] == 4444 && rx640[319] == 0);

    /* 4) Playback software reference ring (six frames in BULK/PSRAM):
     *    volume-scaled PCM pushed by audio_out_write() is interleaved into channel 1. */
    assert(aout->open(aout->self) == XIAOTAI_OK);
    assert(aout->set_enabled(aout->self, true) == XIAOTAI_OK);
    assert(aout->set_volume(aout->self, 50U) == XIAOTAI_OK);
    int16_t tx[320];
    for (size_t i = 0U; i < 320U; ++i) tx[i] = 1000;
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    assert(s_pcm_play_writes == 1U && s_pcm_last_play[0] == 500);
    push_pcm_chunk(777, 640U);
    int16_t rx1280[640] = {0};
    assert(ain->read(ain->self, rx1280, sizeof(rx1280), &got) == XIAOTAI_OK && got == sizeof(rx1280));
    assert(rx1280[0] == 777 && rx1280[1] == 500 && rx1280[638] == 777 && rx1280[639] == 500);

    /* Muted playback pushes zeros to DAC and reference ring. */
    assert(aout->set_muted(aout->self, true) == XIAOTAI_OK);
    for (size_t i = 0U; i < 320U; ++i) tx[i] = 1000;
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    assert(s_pcm_last_play[0] == 0);
    push_pcm_chunk(888, 640U);
    assert(ain->read(ain->self, rx1280, sizeof(rx1280), &got) == XIAOTAI_OK && got == sizeof(rx1280));
    assert(rx1280[0] == 888 && rx1280[1] == 0);
    assert(aout->set_muted(aout->self, false) == XIAOTAI_OK);
    assert(aout->set_volume(aout->self, 100U) == XIAOTAI_OK);

    /* 5) Half a reference block is staged outside the ring. Once the ring
     *    overruns, this older tail must not precede the surviving blocks. */
    for (size_t i = 0U; i < 320U; ++i) tx[i] = 9999;
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    push_pcm_chunk(123, 320U);
    assert(ain->read(ain->self, rx640, sizeof(rx640), &got) == XIAOTAI_OK && got == sizeof(rx640));
    assert(rx640[0] == 123 && rx640[1] == 9999 && rx640[319] == 9999);
    for (int16_t tag = 1; tag <= 18; ++tag) {
        for (size_t i = 0U; i < 320U; ++i) tx[i] = (int16_t)(tag * 100);
        assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    }
    /* Retain the last six complete blocks (120 ms), then zero-fill. */
    for (int16_t expect_tag = 13; expect_tag <= 18; ++expect_tag) {
        push_pcm_chunk(expect_tag, 640U);
        assert(ain->read(ain->self, rx1280, sizeof(rx1280), &got) == XIAOTAI_OK && got == sizeof(rx1280));
        assert(rx1280[1] != 9999);
        assert(rx1280[0] == expect_tag && rx1280[1] == (int16_t)(expect_tag * 100));
        assert(rx1280[638] == expect_tag && rx1280[639] == (int16_t)(expect_tag * 100));
    }
    push_pcm_chunk(99, 640U);
    assert(ain->read(ain->self, rx1280, sizeof(rx1280), &got) == XIAOTAI_OK && got == sizeof(rx1280));
    assert(rx1280[0] == 99 && rx1280[1] == 0);

    /* 6) Close/reopen clears stale reference ring so old frames never bleed into new session. */
    for (size_t i = 0U; i < 320U; ++i) tx[i] = 2222;
    assert(aout->write(aout->self, tx, sizeof(tx)) == XIAOTAI_OK);
    assert(aout->close(aout->self) == XIAOTAI_OK);
    capture_close_timeouts = 2;
    assert(ain->close(ain->self) == XIAOTAI_ERR_TIMEOUT);
    assert(ain->open(ain->self) == XIAOTAI_ERR_TIMEOUT);
    assert(ain->close(ain->self) == XIAOTAI_OK);
    assert(ain->open(ain->self) == XIAOTAI_OK);
    push_pcm_chunk(555, 640U);
    assert(ain->read(ain->self, rx1280, sizeof(rx1280), &got) == XIAOTAI_OK && got == sizeof(rx1280));
    assert(rx1280[0] == 555 && rx1280[1] == 0);
    assert(ain->close(ain->self) == XIAOTAI_OK);

    /* Camera P1 #3 (wrong-frame release UAF guard), P1 #5 (FIFO stale-frame drain &
     * 32-bit monotonic timestamp wraparound), and P2 #9 (SPS type 7 vs IDR type 5). */
    const xiaotai_camera_t *cam = ops->camera(ops->ctx, 0U);
    assert(cam != NULL);
    assert((cam->desc.formats & XIAOTAI_CAMERA_H264) != 0U);
#if !TEST_DUAL_EYE
    /* LCKFB mounts the DVP sensor rotated 90 degrees clockwise (1 quarter turn). */
    assert(cam->desc.rotation == 1U);
#else
    /* MGKFB omits sdk_managed.camera.rotation and defaults to 0 degrees. */
    assert(cam->desc.rotation == 0U);
#endif
    assert(cam->set_power(cam->self, true) == XIAOTAI_OK);
    const xiaotai_camera_mode_t mode = {.width = 640U, .height = 480U, .format = XIAOTAI_CAMERA_H264, .fps = 20U};
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);

    xiaotai_camera_frame_t frame = {0};
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_NOT_FOUND);

    static const uint8_t sps_only[] = {0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E};
    static const uint8_t sps_pps_only[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
    };
    static const uint8_t p_slice[] = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x22, 0x11};
    static const uint8_t sps_pps_idr[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x21,
    };
    static const uint8_t idr_3byte_sc[] = {0x00, 0x00, 0x01, 0x65};

    /* P2 #9: SPS-only (NAL type 7) MUST NOT be misclassified as IDR keyframe! */
    s_fake_time_us = (int64_t)0xFFFFF000ULL;
    xiaotai_beken_sdk_ops_test_set_time_fn(fake_time_us);
    push_cam_frame(sps_only, sizeof(sps_only), 0xFFFFF000ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(sps_only) && !frame.key && frame.skipped == 0U);
    assert(frame.captured_us == (int64_t)0xFFFFF000ULL);

    /* P1 #3 + PR #306: NULL or mismatched data/size/width/height/rows/captured_us/sequence
     * MUST fail with INVALID_ARG and MUST NOT release the active borrowed frame! */
    assert(cam->release(cam->self, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_camera_frame_t bogus = frame;
    bogus.data = sps_only; /* wrong pointer (borrowed frame lives in adapter buffer) */
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.size = frame.size - 1U;
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.width = (uint16_t)(frame.width - 1U);
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.height = (uint16_t)(frame.height - 1U);
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.rows = (uint16_t)(frame.rows - 1U);
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.captured_us = frame.captured_us + 1;
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    bogus = frame;
    bogus.sequence = frame.sequence + 1U;
    assert(cam->release(cam->self, &bogus) == XIAOTAI_ERR_INVALID_ARG);
    /* Active loan is STILL held: close() must still reject with INVALID_STATE. */
    assert(cam->close(cam->self) == XIAOTAI_ERR_INVALID_STATE);
    /* Releasing exact borrowed descriptor succeeds; duplicate release fails. */
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->release(cam->self, &frame) == XIAOTAI_ERR_INVALID_STATE);

    /* Issue #163: H.264 mode MUST NEVER drain/drop valid encoded frames; every
     * IDR/P frame must be delivered in strict FIFO order with skipped == 0 so
     * the H.264 reference chain stays intact. Also verify 32-bit timestamp
     * wraparound (0xFFFFF000 -> 0x00001000 => monotonic +0x2000 = 0x100001000). */
    static const uint8_t p_slice_2[] = {0x00, 0x00, 0x00, 0x01, 0x41, 0x9A, 0x33, 0x44};
    const uint32_t rel_before_h264 = s_cam_releases;
    push_cam_frame(sps_pps_idr, sizeof(sps_pps_idr), 0xFFFFF800ULL);
    push_cam_frame(p_slice, sizeof(p_slice), 0xFFFFFC00ULL);
    push_cam_frame(p_slice_2, sizeof(p_slice_2), 0x00001000ULL);

    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(sps_pps_idr) && memcmp(frame.data, sps_pps_idr, sizeof(sps_pps_idr)) == 0);
    assert(frame.key && frame.skipped == 0U);
    assert(frame.captured_us == (int64_t)0xFFFFF800ULL);
    assert(s_cam_releases == rel_before_h264 + 1U);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);

    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(p_slice) && memcmp(frame.data, p_slice, sizeof(p_slice)) == 0);
    assert(!frame.key && frame.skipped == 0U);
    assert(frame.captured_us == (int64_t)0xFFFFFC00ULL);
    assert(s_cam_releases == rel_before_h264 + 2U);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);

    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(p_slice_2) && memcmp(frame.data, p_slice_2, sizeof(p_slice_2)) == 0);
    assert(!frame.key && frame.skipped == 0U);
    assert(frame.captured_us == (int64_t)0x100001000ULL);
    assert(s_cam_releases == rel_before_h264 + 3U);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);

    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_NOT_FOUND);

    /* Corrupt 0-byte frame before valid H.264 frames: skip only the corrupt frame,
     * never drain the subsequent valid P-frame. */
    push_cam_frame(sps_pps_only, 0U, 0x00001010ULL);
    push_cam_frame(sps_pps_idr, sizeof(sps_pps_idr), 0x00001020ULL);
    push_cam_frame(p_slice, sizeof(p_slice), 0x00001030ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(sps_pps_idr) && frame.key && frame.skipped == 1U);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(p_slice) && !frame.key && frame.skipped == 0U);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_NOT_FOUND);

    /* Minor backward 32-bit jitter (0x00001030 -> 0x00000FF0) must clamp monotonically
     * instead of falsely adding 2^32 (~71 minutes). */
    push_cam_frame(p_slice, sizeof(p_slice), 0x00000FF0ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(!frame.key && frame.captured_us == (int64_t)0x100001030ULL);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);

    /* 3-byte start code IDR right at end of buffer */
    push_cam_frame(idr_3byte_sc, sizeof(idr_3byte_sc), 0x00002000ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.key && frame.captured_us == (int64_t)0x100002000ULL);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);

    assert(cam->request_keyframe(cam->self) == XIAOTAI_OK && s_keyframe_reqs == 1U);
    assert(cam->close(cam->self) == XIAOTAI_OK);

    /* Non-H.264 modes (MJPEG & YUV422) retain latest-frame drain policy and must
     * release every discarded intermediate loan without leaks. */
    static const uint8_t jpeg_old_1[] = {0xFF, 0xD8, 0x11, 0xFF, 0xD9};
    static const uint8_t jpeg_old_2[] = {0xFF, 0xD8, 0x22, 0xFF, 0xD9};
    static const uint8_t jpeg_newest[] = {0xFF, 0xD8, 0x33, 0x44, 0xFF, 0xD9};
    const xiaotai_camera_mode_t jpeg_mode = {.width = 640U, .height = 480U, .format = XIAOTAI_CAMERA_JPEG, .fps = 20U};
    assert(cam->open(cam->self, &jpeg_mode) == XIAOTAI_OK);
    const uint32_t rel_before_jpeg = s_cam_releases;
    push_cam_frame(jpeg_old_1, sizeof(jpeg_old_1), 0x00003000ULL);
    push_cam_frame(jpeg_old_2, 0U, 0x00003100ULL); /* corrupt/empty */
    push_cam_frame(jpeg_old_2, sizeof(jpeg_old_2), 0x00003200ULL);
    push_cam_frame(jpeg_newest, sizeof(jpeg_newest), 0x00003300ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(jpeg_newest) && memcmp(frame.data, jpeg_newest, sizeof(jpeg_newest)) == 0);
    assert(!frame.key && frame.skipped == 3U);
    assert(s_cam_releases == rel_before_jpeg + 4U);
    assert(!s_cam_loan.active);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_ERR_NOT_FOUND);
    assert(cam->close(cam->self) == XIAOTAI_OK);

    static const uint8_t yuv_old[] = {0x10, 0x80, 0x10, 0x80};
    static const uint8_t yuv_newest[] = {0x20, 0x80, 0x20, 0x80};
    const xiaotai_camera_mode_t yuv_mode = {.width = 320U, .height = 240U, .format = XIAOTAI_CAMERA_YUV422, .fps = 15U};
    assert(cam->open(cam->self, &yuv_mode) == XIAOTAI_OK);
    const uint32_t rel_before_yuv = s_cam_releases;
    push_cam_frame(yuv_old, sizeof(yuv_old), 0x00004000ULL);
    push_cam_frame(yuv_old, sizeof(yuv_old), 0x00004100ULL);
    push_cam_frame(yuv_newest, sizeof(yuv_newest), 0x00004200ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.size == sizeof(yuv_newest) && memcmp(frame.data, yuv_newest, sizeof(yuv_newest)) == 0);
    assert(!frame.key && frame.skipped == 2U);
    assert(s_cam_releases == rel_before_yuv + 3U);
    assert(!s_cam_loan.active);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->close(cam->self) == XIAOTAI_OK);

    /* PR #306: After 32-bit microsecond wraparound (>71.5 min uptime), reopening the
     * camera must anchor high 32 bits from xiaotai_time_us() instead of resetting to 0. */
    s_fake_time_us = (int64_t)((2ULL << 32) | 0x00005000ULL);
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    push_cam_frame(sps_pps_idr, sizeof(sps_pps_idr), 0x00005100ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.captured_us == (int64_t)((2ULL << 32) | 0x00005100ULL));
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->close(cam->self) == XIAOTAI_OK);

    /* Reopen straddling a 32-bit wrap: now is just past wrap, first frame came just before wrap. */
    s_fake_time_us = (int64_t)((2ULL << 32) | 0x00000100ULL);
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    push_cam_frame(sps_pps_idr, sizeof(sps_pps_idr), 0xFFFFFF00ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(frame.captured_us == (int64_t)((1ULL << 32) | 0xFFFFFF00ULL));
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->close(cam->self) == XIAOTAI_OK);
    xiaotai_beken_sdk_ops_test_set_time_fn(NULL);

    /* Stale-stream self-healing & hal.h:678 contract in camera_open():
     * 1) Normal already-open stream (no prior close failure): second open() MUST return
     *    INVALID_STATE without closing the active stream!
     * 2) Invalid mode->format MUST return NOT_SUPPORTED without closing either an active
     *    or a stale close-failed stream!
     * 3) After a transient camera_close() failure (BUSY), s_camera.stream stays open with
     *    close_failed=true. Subsequent camera_open() retries close() first:
     *    - If recovery close() fails (TIMEOUT), propagate TIMEOUT (NOT INVALID_STATE).
     *    - When recovery close() succeeds, reopen cleanly!
     * 4) If a frame is actively borrowed, camera_open() MUST still reject with INVALID_STATE. */
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    const uint32_t closes_on_healthy_open = s_cam_close_calls;
    const uint32_t opens_on_healthy_open = s_cam_open_calls;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_INVALID_STATE);
    assert(s_cam_close_calls == closes_on_healthy_open && s_cam_open_calls == opens_on_healthy_open);
    const xiaotai_camera_mode_t bad_fmt_mode = {.width = 640U, .height = 480U, .format = 0xFFU, .fps = 20U};
    assert(cam->open(cam->self, &bad_fmt_mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s_cam_close_calls == closes_on_healthy_open && s_cam_stream.open);

    s_cam_close_next_err = XIAOTAI_ERR_BUSY;
    assert(cam->close(cam->self) == XIAOTAI_ERR_BUSY);
    const uint32_t closes_before_recover = s_cam_close_calls;
    const uint32_t opens_before_recover = s_cam_open_calls;
    /* Invalid format must NOT close or mutate the stale stream before returning NOT_SUPPORTED. */
    assert(cam->open(cam->self, &bad_fmt_mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s_cam_close_calls == closes_before_recover && s_cam_open_calls == opens_before_recover);
    /* Recovery close still fails transiently -> propagates TIMEOUT, NOT INVALID_STATE. */
    s_cam_close_next_err = XIAOTAI_ERR_TIMEOUT;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_TIMEOUT);
    assert(s_cam_close_calls == closes_before_recover + 1U);
    assert(s_cam_open_calls == opens_before_recover);
    /* Next open succeeds after stale close succeeds, and clears close_failed so double-open rejects again! */
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    assert(s_cam_close_calls == closes_before_recover + 2U);
    assert(s_cam_open_calls == opens_before_recover + 1U);
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_INVALID_STATE);
    assert(s_cam_close_calls == closes_before_recover + 2U);
    /* With an active borrowed frame, camera_open() must still fail with INVALID_STATE without closing. */
    push_cam_frame(sps_pps_idr, sizeof(sps_pps_idr), 0x00006000ULL);
    assert(cam->borrow(cam->self, &frame) == XIAOTAI_OK);
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_INVALID_STATE);
    assert(cam->release(cam->self, &frame) == XIAOTAI_OK);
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

    /* P0 large transfer (> 4092 B > 244 B): 320x8 RGB565 = 5120 B via L6 st7789 */
    uint16_t pixels[320 * 8];
    memset(pixels, 0xAA, sizeof(pixels));
    const xiaotai_rect_t rect = {.x = 0U, .y = 0U, .width = 320U, .height = 8U};
    const uint32_t bytes_before = s_spi_bytes;
    assert(disp->present(disp->self, &rect, pixels) == XIAOTAI_OK);
    assert(s_spi_bytes - bytes_before >= sizeof(pixels));

    /* Out-of-bounds present rejected cleanly */
    const xiaotai_rect_t oob = {.x = 300U, .y = 0U, .width = 21U, .height = 2U};
    assert(disp->present(disp->self, &oob, pixels) == XIAOTAI_ERR_INVALID_ARG);

    /* P1 #2 Backlight off -> on -> off -> on regression test (active-low GPIO25) */
    assert(disp->set_backlight(disp->self, 100U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 0U); /* ON */
    assert(disp->set_backlight(disp->self, 0U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 1U); /* OFF */
    assert(disp->set_backlight(disp->self, 80U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 0U); /* MUST turn back ON after off! */
    assert(disp->set_backlight(disp->self, 0U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 1U); /* OFF again */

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

    /* Dual-eye backlight off -> on -> off -> on (active-high GPIO25) */
    assert(disp->set_backlight(disp->self, 100U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 1U);
    assert(disp->set_backlight(disp->self, 0U) == XIAOTAI_OK);
    assert(s_pin_level[25] == 0U);
    assert(disp->set_backlight(disp->self, 50U) == XIAOTAI_OK);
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
