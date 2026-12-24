// SPDX-License-Identifier: MIT
/* Host unit tests for port/beken/ capability discovery, 4 peripheral buses,
 * GPIO42/43 I2C & DVP camera SCCB shared mutex (concurrency + error-path unlock),
 * D4 QSPI1 transparent SPI acceleration, H.264 IDR keyframe reset, and media
 * stream channels. */
#include "bus_bk.h"
#include "chip_suite.h"
#include "i2c_lock.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/spi.h"

#include <audio_play.h>
#include <audio_record.h>
#include <components/bk_camera_ctlr.h>
#include <driver/gpio.h>
#include <driver/i2c.h>
#include <driver/lcd_spi.h>
#include <driver/pwm.h>
#include <driver/qspi.h>
#include <driver/spi.h>
#include <gpio_driver.h>
#include <modules/aec.h>

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void pins_bk_test_shutdown(void);

/* ----------------------------------------------------------- mock Armino SDK */

static struct {
    atomic_bool hw_i2c1_active;
    atomic_int i2c1_overlap_faults;
    int i2c_init_calls[4];
    int i2c_deinit_calls[4];
    int i2c_write_calls;
    int i2c_read_calls;
    int i2c_mem_read_calls;
    bk_err_t i2c_next_err;

    bool cam_block_open;
    xiaotai_signal_t cam_in_open;
    xiaotai_signal_t cam_resume_open;
    avdk_err_t cam_open_err;
    avdk_err_t cam_close_err;
    int cam_idr_calls;
    const bk_dvp_callback_t *cam_cbs;

    uint32_t spi_clocked_bytes;
    uint32_t qspi_write_calls;
    uint32_t qspi_write_bytes;
    bool qspi_inited;
    uint32_t external_cs_active;

    uint32_t gpio_levels[64];
    gpio_isr_t gpio_isrs[64];
    bool gpio_irq_enabled[64];

    int pwm_init_calls;
    int pwm_stop_calls;
    uint32_t pwm_last_period;
    uint32_t pwm_last_duty;

    int lcd_partial_calls;
    int lcd_frame_calls;
    int lcd_wait_calls;
    uint8_t lcd_last_bus;

    int pcm_reads;
    int pcm_writes;
    int aec_procs;
} m;

static void check_i2c1_enter(uint32_t id)
{
    if (id == 1U) {
        if (atomic_exchange_explicit(&m.hw_i2c1_active, true, memory_order_acq_rel)) {
            atomic_fetch_add_explicit(&m.i2c1_overlap_faults, 1, memory_order_relaxed);
        }
    }
}

static void check_i2c1_leave(uint32_t id)
{
    if (id == 1U) {
        atomic_store_explicit(&m.hw_i2c1_active, false, memory_order_release);
    }
}

bk_err_t bk_i2c_init(i2c_id_t id, const i2c_config_t *cfg)
{
    (void)cfg;
    if (id < 4U) ++m.i2c_init_calls[id];
    return BK_OK;
}

bk_err_t bk_i2c_deinit(i2c_id_t id)
{
    if (id < 4U) ++m.i2c_deinit_calls[id];
    return BK_OK;
}

bk_err_t bk_i2c_master_write(i2c_id_t id, uint16_t dev_addr, const uint8_t *data,
                             uint32_t size, uint32_t timeout_ms)
{
    (void)dev_addr; (void)data; (void)size; (void)timeout_ms;
    check_i2c1_enter(id);
    ++m.i2c_write_calls;
    xiaotai_delay_ms(2U);
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c1_leave(id);
    return rc;
}

bk_err_t bk_i2c_master_read(i2c_id_t id, uint16_t dev_addr, uint8_t *data,
                            uint32_t size, uint32_t timeout_ms)
{
    (void)dev_addr; (void)timeout_ms;
    check_i2c1_enter(id);
    ++m.i2c_read_calls;
    if (data && size) memset(data, 0x5A, size);
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c1_leave(id);
    return rc;
}

bk_err_t bk_i2c_memory_read(i2c_id_t id, const i2c_mem_param_t *param)
{
    check_i2c1_enter(id);
    ++m.i2c_mem_read_calls;
    if (param && param->data && param->data_size) {
        memset(param->data, 0xA5, param->data_size);
    }
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c1_leave(id);
    return rc;
}

bk_err_t bk_spi_init(spi_id_t id, const spi_config_t *cfg) { (void)id; (void)cfg; return BK_OK; }
bk_err_t bk_spi_deinit(spi_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_spi_write_bytes(spi_id_t id, const void *data, uint32_t size)
{
    (void)id; (void)data;
    m.spi_clocked_bytes += size;
    return BK_OK;
}
bk_err_t bk_spi_transmit(spi_id_t id, const void *tx, uint32_t tx_size, void *rx, uint32_t rx_size)
{
    (void)id; (void)tx;
    m.spi_clocked_bytes += tx_size;
    if (rx && rx_size) memset(rx, 0x3C, rx_size);
    return BK_OK;
}

bk_err_t bk_qspi_driver_init(void) { m.qspi_inited = true; return BK_OK; }
bk_err_t bk_qspi_write(qspi_id_t id, const void *data, uint32_t size)
{
    (void)id; (void)data;
    ++m.qspi_write_calls;
    m.qspi_write_bytes += size;
    m.spi_clocked_bytes += size;
    return BK_OK;
}

bk_err_t gpio_dev_unmap(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_enable_output(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_disable_output(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_enable_input(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_set_output_high(gpio_id_t id) { if (id < 64U) m.gpio_levels[id] = 1U; return BK_OK; }
bk_err_t bk_gpio_set_output_low(gpio_id_t id) { if (id < 64U) m.gpio_levels[id] = 0U; return BK_OK; }
uint32_t bk_gpio_get_input(gpio_id_t id) { return id < 64U ? m.gpio_levels[id] : 0U; }
bk_err_t bk_gpio_set_interrupt_type(gpio_id_t id, gpio_int_type_t type) { (void)id; (void)type; return BK_OK; }
bk_err_t bk_gpio_register_isr(gpio_id_t id, gpio_isr_t isr) { if (id < 64U) m.gpio_isrs[id] = isr; return BK_OK; }
bk_err_t bk_gpio_enable_interrupt(gpio_id_t id) { if (id < 64U) m.gpio_irq_enabled[id] = true; return BK_OK; }
bk_err_t bk_gpio_disable_interrupt(gpio_id_t id) { if (id < 64U) m.gpio_irq_enabled[id] = false; return BK_OK; }

bk_err_t bk_pwm_init(pwm_chan_t ch, const pwm_init_config_t *cfg)
{
    (void)ch;
    ++m.pwm_init_calls;
    m.pwm_last_period = cfg->period_cycle;
    m.pwm_last_duty = cfg->duty_cycle;
    return BK_OK;
}
bk_err_t bk_pwm_start(pwm_chan_t ch) { (void)ch; return BK_OK; }
bk_err_t bk_pwm_stop(pwm_chan_t ch) { (void)ch; ++m.pwm_stop_calls; return BK_OK; }
bk_err_t bk_pwm_deinit(pwm_chan_t ch) { (void)ch; return BK_OK; }

bk_err_t bk_lcd_spi_partial_display(uint8_t id, const lcd_display_area_t *area, uint8_t *pixels)
{
    (void)area; (void)pixels;
    ++m.lcd_partial_calls;
    m.lcd_last_bus = id;
    return BK_OK;
}
bk_err_t bk_lcd_spi_frame_display(uint8_t id, uint8_t *pixels, uint32_t size)
{
    (void)pixels; (void)size;
    ++m.lcd_frame_calls;
    m.lcd_last_bus = id;
    return BK_OK;
}
bk_err_t bk_lcd_spi_wait_display_complete(uint8_t id)
{
    (void)id;
    ++m.lcd_wait_calls;
    return BK_OK;
}

static int s_dummy_cam_obj;
avdk_err_t bk_camera_dvp_ctlr_new(bk_camera_ctlr_handle_t *handle, const bk_dvp_ctlr_config_t *cfg)
{
    m.cam_cbs = cfg->cbs;
    *handle = &s_dummy_cam_obj;
    return AVDK_ERR_OK;
}

avdk_err_t bk_camera_open(bk_camera_ctlr_handle_t handle)
{
    (void)handle;
    check_i2c1_enter(1U);
    if (m.cam_block_open) {
        xiaotai_signal_give(&m.cam_in_open);
        (void)xiaotai_signal_take(&m.cam_resume_open, 2000U);
    }
    const avdk_err_t rc = m.cam_open_err;
    check_i2c1_leave(1U);
    return rc;
}

avdk_err_t bk_camera_close(bk_camera_ctlr_handle_t handle)
{
    (void)handle;
    check_i2c1_enter(1U);
    xiaotai_delay_ms(2U);
    const avdk_err_t rc = m.cam_close_err;
    check_i2c1_leave(1U);
    return rc;
}

avdk_err_t bk_camera_delete(bk_camera_ctlr_handle_t handle) { (void)handle; return AVDK_ERR_OK; }

avdk_err_t bk_camera_ioctl(bk_camera_ctlr_handle_t handle, dvp_ioctl_cmd_t cmd, void *arg)
{
    (void)handle; (void)arg;
    if (cmd == DVP_IOCTL_CMD_H264_IDR_RESET) ++m.cam_idr_calls;
    return AVDK_ERR_OK;
}

struct audio_record { uint32_t rate; };
struct audio_play { uint32_t rate; };
static struct audio_record s_rec;
static struct audio_play s_play;

audio_record_t *audio_record_create(audio_record_type_t type, const audio_record_cfg_t *cfg)
{
    (void)type;
    s_rec.rate = cfg->sampRate;
    return &s_rec;
}
bk_err_t audio_record_open(audio_record_t *rec) { (void)rec; return BK_OK; }
int audio_record_read_data(audio_record_t *rec, char *buf, uint32_t size)
{
    (void)rec;
    ++m.pcm_reads;
    memset(buf, 0x11, size);
    return (int)size;
}
bk_err_t audio_record_control(audio_record_t *rec, audio_record_ctl_t ctl) { (void)rec; (void)ctl; return BK_OK; }
bk_err_t audio_record_destroy(audio_record_t *rec) { (void)rec; return BK_OK; }

audio_play_t *audio_play_create(audio_play_type_t type, const audio_play_cfg_t *cfg)
{
    (void)type;
    s_play.rate = cfg->sampRate;
    return &s_play;
}
bk_err_t audio_play_open(audio_play_t *play) { (void)play; return BK_OK; }
int audio_play_write_data(audio_play_t *play, char *buf, uint32_t size)
{
    (void)play; (void)buf;
    ++m.pcm_writes;
    return (int)size;
}
bk_err_t audio_play_control(audio_play_t *play, audio_play_ctl_t ctl) { (void)play; (void)ctl; return BK_OK; }
bk_err_t audio_play_destroy(audio_play_t *play) { (void)play; return BK_OK; }

uint32_t aec_size(uint32_t delay_max) { (void)delay_max; return 256U; }
void aec_init(AECContext *aec, int16_t sample_rate) { (void)aec; (void)sample_rate; }
void aec_proc(AECContext *aec, int16_t *ref, int16_t *mic, int16_t *out)
{
    (void)aec;
    ++m.aec_procs;
    for (int i = 0; i < 160; ++i) out[i] = (int16_t)(mic[i] - ref[i]);
}

/* ----------------------------------------------------------- test routines */

static void test_capabilities(void)
{
    static const uint32_t ids[] = {
        XIAOTAI_CHIP_DISCOVERY, XIAOTAI_CHIP_SYSTEM, XIAOTAI_CHIP_NETWORK,
        XIAOTAI_CHIP_STORAGE, XIAOTAI_CHIP_HTTP, XIAOTAI_CHIP_MQTT,
        XIAOTAI_CHIP_I2C, XIAOTAI_CHIP_SPI, XIAOTAI_CHIP_GPIO, XIAOTAI_CHIP_PWM,
        XIAOTAI_CHIP_PCM, XIAOTAI_CHIP_DISPLAY, XIAOTAI_CHIP_CAMERA, XIAOTAI_CHIP_CODEC,
    };
    for (size_t i = 0U; i < sizeof(ids) / sizeof(ids[0]); ++i) {
        const xiaotai_chip_cap_t *cap = xiaotai_chip_query(ids[i]);
        assert(cap != NULL);
        assert(chip_check_cap(cap, ids[i], 0U) == XIAOTAI_OK);
    }
    assert(xiaotai_chip_query(999U) == NULL);
}

static xiaotai_err_t spi_ext_select(void *ctx, uint32_t active)
{
    (void)ctx;
    m.external_cs_active = active;
    return XIAOTAI_OK;
}
static uint32_t spi_clocked_bytes(void *ctx) { (void)ctx; return m.spi_clocked_bytes; }

static void test_spi_and_d4_qspi1(void)
{
    /* Standard SPI0 passes full chip_suite SPI conformance checks. */
    assert(bus_bk_route_spi(0U, 15, 16, 14) == XIAOTAI_OK);
    const chip_spi_fixture_t f = {
        .controller = 0U,
        .native_cs = 17U,
        .hz = 10000000U,
        .ctx = NULL,
        .select_external = spi_ext_select,
        .clocked_bytes = spi_clocked_bytes,
    };
    assert(chip_check_spi(xiaotai_chip_query(XIAOTAI_CHIP_SPI), &f) == 0);

    /* D4 transparent QSPI1 acceleration on GPIO2 (CLK) + GPIO4 (MOSI), write-only. */
    assert(bus_bk_route_spi(1U, 4, -1, 2) == XIAOTAI_OK);
    const xiaotai_spi_ops_t *spi = (const xiaotai_spi_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_SPI)->ops;
    xiaotai_spi_t *dev = NULL;
    assert(spi->open(1U, 3U, 0U, 40000000U, &dev) == XIAOTAI_OK && dev != NULL);
    assert(m.qspi_inited);
    const uint8_t payload[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    const xiaotai_spi_segment_t seg = {.tx = payload, .rx = NULL, .bytes = sizeof(payload), .pulse_cs = 0U};
    assert(spi->transfer(dev, &seg, 1U, 100U) == XIAOTAI_OK);
    assert(m.qspi_write_calls == 1U && m.qspi_write_bytes == sizeof(payload));
    assert(spi->close(dev) == XIAOTAI_OK);
}

typedef struct {
    const xiaotai_i2c_ops_t *ops;
    xiaotai_i2c_t *bus;
    xiaotai_signal_t started;
    xiaotai_signal_t finished;
    xiaotai_err_t result;
} i2c_worker_arg_t;

static void i2c_contender_task(void *arg)
{
    i2c_worker_arg_t *w = (i2c_worker_arg_t *)arg;
    const uint8_t reg = 0x02U;
    uint8_t rx[4] = {0};
    xiaotai_signal_give(&w->started);
    w->result = w->ops->transfer(w->bus, 0x38U, &reg, 1U, rx, sizeof(rx), 1000U);
    xiaotai_signal_give(&w->finished);
    xiaotai_task_exit();
}

typedef struct {
    const xiaotai_stream_ops_t *ops;
    const xiaotai_stream_config_t *cfg;
    xiaotai_stream_t *stream;
    uint32_t align;
    xiaotai_err_t err;
    xiaotai_signal_t done;
} cam_open_worker_t;

static void cam_open_task(void *arg)
{
    cam_open_worker_t *w = (cam_open_worker_t *)arg;
    w->err = w->ops->open(w->cfg, &w->stream, &w->align);
    xiaotai_signal_give(&w->done);
    xiaotai_task_exit();
}

static void test_shared_i2c_camera_mutex_and_h264(void)
{
    assert(xiaotai_signal_init(&m.cam_in_open) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&m.cam_resume_open) == XIAOTAI_OK);

    /* Route I2C controller 1 to GPIO42 (SCL) / GPIO43 (SDA) for FT6336 touch. */
    assert(bus_bk_route_i2c(1U, 43, 42, BUS_BK_I2C_SINGLE_MASTER) == XIAOTAI_OK);
    const xiaotai_i2c_ops_t *i2c = (const xiaotai_i2c_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    const xiaotai_stream_ops_t *cam = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_CAMERA)->ops;

    xiaotai_i2c_t *touch_bus = NULL;
    assert(i2c->open(1U, 400000U, &touch_bus) == XIAOTAI_OK && touch_bus != NULL);
    assert(m.i2c_init_calls[1] == 1 && bk_i2c_shared_hw_refs(1U) == 1U);

    /* 1. Touch I2C transfer error path MUST release shared lock cleanly. */
    m.i2c_next_err = BK_ERR_I2C_NACK;
    const uint8_t reg = 0x02U;
    uint8_t buf[4] = {0};
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(bus_bk_i2c_shared_lock(1U, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(1U);

    /* 2. Camera open failure MUST release shared lock AND not deinit touch I2C. */
    const xiaotai_stream_config_t cam_cfg = {
        .struct_size = sizeof(cam_cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_H264,
        .width = 640U,
        .height = 480U,
    };
    xiaotai_stream_t *cam_stream = NULL;
    uint32_t align = 0U;
    m.cam_open_err = AVDK_ERR_GENERIC;
    assert(cam->open(&cam_cfg, &cam_stream, &align) == XIAOTAI_FAIL && cam_stream == NULL);
    assert(m.i2c_init_calls[1] == 1 && m.i2c_deinit_calls[1] == 0 && bk_i2c_shared_hw_refs(1U) == 1U);
    assert(bus_bk_i2c_shared_lock(1U, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(1U);
    m.cam_open_err = AVDK_ERR_OK;

    /* 3. Deterministic concurrency test: hold camera open inside bk_camera_open()
     * SCCB phase on controller 1 while a concurrent touch I2C transfer tries to
     * run on the exact same GPIO42/43 controller. Assert strict mutual exclusion
     * (0 overlaps), blocking until camera releases lock, and no duplicate init. */
    cam_open_worker_t cam_worker = {.ops = cam, .cfg = &cam_cfg};
    assert(xiaotai_signal_init(&cam_worker.done) == XIAOTAI_OK);
    i2c_worker_arg_t i2c_worker = {.ops = i2c, .bus = touch_bus};
    assert(xiaotai_signal_init(&i2c_worker.started) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&i2c_worker.finished) == XIAOTAI_OK);

    m.cam_block_open = true;
    xiaotai_task_t cam_task, i2c_task;
    const xiaotai_task_config_t c_tcfg = {
        .name = "cam_open_t", .entry = cam_open_task, .arg = &cam_worker,
        .stack_bytes = 4096U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 3U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&c_tcfg, &cam_task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&m.cam_in_open, 1000U));

    /* Now camera is actively inside bk_camera_open() holding controller 1's lock.
     * Launch touch I2C transfer on controller 1; it MUST block, not overlap! */
    const xiaotai_task_config_t i_tcfg = {
        .name = "i2c_contend", .entry = i2c_contender_task, .arg = &i2c_worker,
        .stack_bytes = 4096U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 3U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&i_tcfg, &i2c_task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&i2c_worker.started, 1000U));
    xiaotai_delay_ms(20U);
    assert(!xiaotai_signal_take(&i2c_worker.finished, 0U));
    assert(atomic_load(&m.i2c1_overlap_faults) == 0);

    /* Unblock camera open; both camera open and touch I2C transfer must succeed with 0 overlaps. */
    m.cam_block_open = false;
    xiaotai_signal_give(&m.cam_resume_open);
    assert(xiaotai_signal_take(&cam_worker.done, 1000U));
    assert(xiaotai_signal_take(&i2c_worker.finished, 1000U));
    assert(cam_worker.err == XIAOTAI_OK && cam_worker.stream != NULL);
    assert(i2c_worker.result == XIAOTAI_OK);
    assert(atomic_load(&m.i2c1_overlap_faults) == 0);
    assert(m.i2c_init_calls[1] == 1 && bk_i2c_shared_hw_refs(1U) == 2U);
    cam_stream = cam_worker.stream;

    xiaotai_signal_deinit(&i2c_worker.finished);
    xiaotai_signal_deinit(&i2c_worker.started);
    xiaotai_signal_deinit(&cam_worker.done);

    /* 5. Request H.264 IDR keyframe via DVP_IOCTL_CMD_H264_IDR_RESET. */
    assert(xiaotai_bk_camera_request_keyframe(cam_stream) == XIAOTAI_OK);
    assert(m.cam_idr_calls == 1);

    /* 6. Deliver one H.264 frame, acquire loan, verify close() returns BUSY while loaned, release. */
    assert(m.cam_cbs != NULL && m.cam_cbs->malloc != NULL && m.cam_cbs->complete != NULL);
    frame_buffer_t *fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
    assert(fb != NULL);
    fb->frame[0] = 0x00; fb->frame[1] = 0x00; fb->frame[2] = 0x00; fb->frame[3] = 0x01; fb->frame[4] = 0x65;
    fb->length = 64U;
    m.cam_cbs->complete(IMAGE_H264, fb);

    xiaotai_loan_t *loan = NULL;
    const uint8_t *fdata = NULL;
    xiaotai_buffer_t finfo = {.struct_size = sizeof(finfo)};
    assert(cam->acquire(cam_stream, &loan, &fdata, &finfo, 100U) == XIAOTAI_OK);
    assert(loan != NULL && fdata != NULL && finfo.bytes == 64U && finfo.width == 640U && finfo.height == 480U);
    assert(cam->close(cam_stream, 0U) == XIAOTAI_ERR_BUSY);
    assert(cam->release(loan) == XIAOTAI_OK);

    /* 7. Camera close error path STILL releases shared lock (no deadlock). */
    m.cam_close_err = AVDK_ERR_GENERIC;
    assert(cam->close(cam_stream, 100U) == XIAOTAI_FAIL);
    assert(bus_bk_i2c_shared_lock(1U, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(1U);
    m.cam_close_err = AVDK_ERR_OK;

    /* 8. Successful camera close + touch I2C close deinitializes hardware exactly once. */
    assert(cam->close(cam_stream, 100U) == XIAOTAI_OK);
    assert(m.i2c_deinit_calls[1] == 0 && bk_i2c_shared_hw_refs(1U) == 1U);
    assert(i2c->close(touch_bus) == XIAOTAI_OK);
    assert(m.i2c_deinit_calls[1] == 1 && bk_i2c_shared_hw_refs(1U) == 0U);
    assert(atomic_load(&m.i2c1_overlap_faults) == 0);

    xiaotai_signal_deinit(&m.cam_resume_open);
    xiaotai_signal_deinit(&m.cam_in_open);
}

static atomic_int s_gpio_irq_hits;
static xiaotai_signal_t s_gpio_irq_sig;
static void test_gpio_irq_cb(void *ctx, uint32_t level, uint64_t timestamp_us)
{
    (void)ctx; (void)level; (void)timestamp_us;
    atomic_fetch_add_explicit(&s_gpio_irq_hits, 1, memory_order_release);
    xiaotai_signal_give(&s_gpio_irq_sig);
}

static void test_gpio_pwm_and_media_channels(void)
{
    /* GPIO task-mode IRQ + read/write. */
    assert(xiaotai_signal_init(&s_gpio_irq_sig) == XIAOTAI_OK);
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    xiaotai_gpio_t *pin = NULL;
    assert(gpio->open(7U, XIAOTAI_GPIO_INPUT, 0U, 100U, &pin) == XIAOTAI_OK && pin != NULL);
    assert(gpio->subscribe(pin, XIAOTAI_GPIO_FALLING, XIAOTAI_GPIO_TASK, test_gpio_irq_cb, NULL) == XIAOTAI_OK);
    assert(m.gpio_isrs[7] != NULL && m.gpio_irq_enabled[7]);
    m.gpio_levels[7] = 0U;
    m.gpio_isrs[7](7U);
    assert(xiaotai_signal_take(&s_gpio_irq_sig, 1000U));
    assert(atomic_load(&s_gpio_irq_hits) == 1);
    assert(gpio->unsubscribe(pin, 100U) == XIAOTAI_OK);
    assert(gpio->close(pin) == XIAOTAI_OK);
    xiaotai_signal_deinit(&s_gpio_irq_sig);

    /* PWM quantization + non-endpoint rejection. */
    const xiaotai_pwm_ops_t *pwm = (const xiaotai_pwm_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_t *ch = NULL;
    assert(pwm->open(25U, &ch) == XIAOTAI_OK && ch != NULL);
    uint32_t actual_hz = 0U, actual_ppm = 0U;
    assert(pwm->set(ch, 1000U, 500000U, &actual_hz, &actual_ppm) == XIAOTAI_OK);
    assert(actual_hz == 1000U && actual_ppm == 500000U);
    assert(pwm->set(ch, 40000U, 1U, &actual_hz, &actual_ppm) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(pwm->close(ch) == XIAOTAI_OK);

    /* Display: single screen REGION (ep 0 -> bus 1) & dual eye FULL (ep 1 -> bus 0). */
    const xiaotai_stream_ops_t *disp = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY)->ops;
    xiaotai_stream_t *d0 = NULL, *d1 = NULL;
    uint32_t align = 0U;
    const xiaotai_stream_config_t d0_cfg = {
        .struct_size = sizeof(d0_cfg), .endpoint = 0U, .mode = XIAOTAI_DISPLAY_REGION,
        .format = XIAOTAI_FORMAT_RGB565LE, .width = 320U, .height = 240U,
    };
    const xiaotai_stream_config_t d1_cfg = {
        .struct_size = sizeof(d1_cfg), .endpoint = 1U, .mode = XIAOTAI_DISPLAY_FULL,
        .format = XIAOTAI_FORMAT_RGB565LE, .width = 160U, .height = 160U,
    };
    assert(disp->open(&d0_cfg, &d0, &align) == XIAOTAI_OK);
    assert(disp->open(&d1_cfg, &d1, &align) == XIAOTAI_OK);
    uint8_t strip[320U * 2U * 2U] = {0};
    const xiaotai_buffer_t d0_info = {
        .struct_size = sizeof(d0_info), .capacity = sizeof(strip), .bytes = sizeof(strip),
        .x = 0U, .y = 0U, .width = 320U, .height = 2U,
    };
    xiaotai_job_t *job = NULL;
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 99U;
    assert(disp->submit(d0, strip, &d0_info, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->close(d0, 0U) == XIAOTAI_ERR_BUSY);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0U);
    assert(m.lcd_partial_calls == 1 && m.lcd_last_bus == 1U);
    assert(disp->close(d0, 100U) == XIAOTAI_OK);

    uint8_t *eye = (uint8_t *)calloc(1U, 160U * 160U * 2U);
    assert(eye != NULL);
    const xiaotai_buffer_t d1_info = {
        .struct_size = sizeof(d1_info), .capacity = 160U * 160U * 2U, .bytes = 160U * 160U * 2U,
        .x = 0U, .y = 0U, .width = 160U, .height = 160U,
    };
    assert(disp->submit(d1, eye, &d1_info, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(m.lcd_frame_calls == 1 && m.lcd_last_bus == 0U);
    assert(disp->close(d1, 100U) == XIAOTAI_OK);
    free(eye);

    /* PCM capture (16 kHz) & playback (8 kHz). */
    const xiaotai_stream_ops_t *pcm = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PCM)->ops;
    xiaotai_stream_t *mic = NULL, *spk = NULL;
    const xiaotai_stream_config_t mic_cfg = {
        .struct_size = sizeof(mic_cfg), .endpoint = 0U, .mode = XIAOTAI_PCM_CAPTURE,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000U, .channels = 1U,
    };
    const xiaotai_stream_config_t spk_cfg = {
        .struct_size = sizeof(spk_cfg), .endpoint = 0U, .mode = XIAOTAI_PCM_PLAYBACK,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 8000U, .channels = 1U,
    };
    assert(pcm->open(&mic_cfg, &mic, &align) == XIAOTAI_OK);
    assert(pcm->open(&spk_cfg, &spk, &align) == XIAOTAI_OK);
    xiaotai_loan_t *mloan = NULL;
    const uint8_t *mdata = NULL;
    xiaotai_buffer_t minfo = {.struct_size = sizeof(minfo)};
    assert(pcm->acquire(mic, &mloan, &mdata, &minfo, 100U) == XIAOTAI_OK && minfo.bytes == 640U);
    assert(pcm->release(mloan) == XIAOTAI_OK);
    assert(pcm->close(mic, 100U) == XIAOTAI_OK);

    int16_t spk_pcm[160] = {0};
    const xiaotai_buffer_t sinfo = {.struct_size = sizeof(sinfo), .capacity = sizeof(spk_pcm), .bytes = sizeof(spk_pcm)};
    assert(pcm->submit(spk, (const uint8_t *)spk_pcm, &sinfo, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(pcm->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(pcm->close(spk, 100U) == XIAOTAI_OK);

    /* Codec AEC (8 kHz, 160 samples). */
    const xiaotai_stream_ops_t *codec = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_CODEC)->ops;
    xiaotai_stream_t *aec = NULL;
    const xiaotai_stream_config_t aec_cfg = {
        .struct_size = sizeof(aec_cfg), .endpoint = 0U, .mode = XIAOTAI_CODEC_AEC,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 8000U, .channels = 1U,
    };
    assert(codec->open(&aec_cfg, &aec, &align) == XIAOTAI_OK);
    int16_t in_mic[160], in_ref[160], out_aec[160];
    for (int i = 0; i < 160; ++i) { in_mic[i] = 100; in_ref[i] = 30; }
    const xiaotai_buffer_t ainfo = {.struct_size = sizeof(ainfo), .capacity = sizeof(in_mic), .bytes = sizeof(in_mic)};
    assert(codec->submit(aec, (const uint8_t *)in_mic, &ainfo, (const uint8_t *)in_ref,
                         (uint8_t *)out_aec, sizeof(out_aec), &job) == XIAOTAI_OK);
    assert(codec->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == sizeof(out_aec));
    assert(out_aec[0] == 70 && m.aec_procs == 1);
    assert(codec->close(aec, 100U) == XIAOTAI_OK);
}

int main(void)
{
    test_capabilities();
    test_spi_and_d4_qspi1();
    test_shared_i2c_camera_mutex_and_h264();
    test_gpio_pwm_and_media_channels();
    pins_bk_test_shutdown();
    bk_i2c_shared_test_reset();
    puts("port_beken_chip_bus: ok");
    return 0;
}
