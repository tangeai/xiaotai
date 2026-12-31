// SPDX-License-Identifier: MIT
/* Host unit tests for port/beken/ capability discovery, 4 peripheral buses,
 * default GPIO42/43 I2C controller 2 (SIM_I2C1) & DVP camera SCCB shared mutex
 * (concurrency, error-path unlock, close-failure rollback, bus restore),
 * camera 3-arg complete error-frame dropping, D4 QSPI1 SPI acceleration,
 * GPIO dual-edge flipping, display stride/overflow, and PCM capture timeout. */
#include "bus_bk.h"
#include "chip_suite.h"
#include "i2c_lock.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/mem.h"
#include "xiaotai_mem_host.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/spi.h"

#include <audio_play.h>
#include <audio_record.h>
#include <task.h>
#include <components/bk_camera_ctlr.h>
#include <driver/gpio.h>
#include <driver/h264.h>
#include <driver/i2c.h>
#include <driver/lcd_spi.h>
#include <driver/pwm.h>
#include <driver/qspi.h>
#include <driver/spi.h>
#include <frame_buffer.h>
#include <gpio_driver.h>
#include <modules/aec.h>

#include <assert.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void pins_bk_test_shutdown(void);
void xiaotai_bk_camera_test_reset(void);

/* ----------------------------------------------------------- mock Armino SDK */

static struct {
    atomic_bool hw_i2c_active[4];
    atomic_int i2c_overlap_faults;
    bool i2c_hw_inited[4];
    int i2c_init_calls[4];
    int i2c_deinit_calls[4];
    int i2c_write_calls;
    int i2c_read_calls;
    int i2c_mem_write_calls;
    int i2c_mem_read_calls;
    bk_err_t i2c_init_next_err;
    bk_err_t i2c_next_err;

    bool cam_block_open;
    xiaotai_signal_t cam_in_open;
    xiaotai_signal_t cam_resume_open;
    avdk_err_t cam_open_err;
    avdk_err_t cam_close_err;
    avdk_err_t cam_set_frame_cfg_err;
    bool cam_hw_opened;
    uint16_t cam_ctlr_img_fmt;
    uint16_t cam_ctlr_reserved_w;
    int cam_new_calls;
    int cam_delete_calls;
    bk_camera_ctlr_handle_t cam_last_opened_handle;
    int cam_close_calls;
    int cam_idr_calls;
    int cam_set_frame_cfg_calls;
    bk_dvp_frame_config_t cam_last_frame_cfg;
    int cam_h264_fps_calls;
    uint32_t cam_last_h264_fps;
    bk_err_t cam_h264_fps_next_err;
    int cam_encode_malloc_calls;
    int cam_encode_free_calls;
    int cam_encode_outstanding;
    uint8_t cam_last_i2c_id;
    const bk_dvp_callback_t *cam_cbs;

    uint32_t spi_clocked_bytes;
    uint32_t qspi_write_calls;
    uint32_t qspi_write_bytes;
    uint32_t qspi_cmd_calls;
    uint32_t qspi_max_write_chunk;
    uint32_t qspi_init_hz[2];
    bool qspi_inited;
    bool qspi_id_inited[2];
    int qspi_deinit_calls[2];
    uint8_t qspi_staged[244];
    uint32_t qspi_staged_len;
    uint8_t qspi_wire_log[4200];
    uint32_t qspi_wire_len;
    bool qspi_cs_was_high_mid_xfer;
    uint32_t external_cs_active;

    uint32_t gpio_levels[64];
    gpio_isr_t gpio_isrs[64];
    gpio_int_type_t gpio_int_types[64];
    bool gpio_irq_enabled[64];
    gpio_config_t gpio_configs[64];
    int gpio_set_config_calls[64];
    int gpio_disable_pull_calls[64];
    int gpio_disable_output_calls[64];
    int gpio_disable_irq_calls[64];
    int gpio_unmap_calls[64];
    int gpio_high_calls[64];
    int gpio_low_calls[64];
    int64_t gpio_high_us[64];
    int64_t gpio_low_us[64];
    uint32_t gpio_seq;
    uint32_t gpio_high_seq[64];
    uint32_t gpio_low_seq[64];
    uint8_t cam_last_reset_pin;
    uint32_t cam_open_seen_reset_level;
    bool cam_sim_dvp_raise_reset;
    bk_err_t gpio_unmap_next_err;
    bk_err_t gpio_set_config_next_err;

    int pwm_init_calls;
    int pwm_stop_calls;
    bk_err_t next_pwm_start_err;
    uint32_t pwm_last_channel;
    uint32_t pwm_last_period;
    uint32_t pwm_last_duty;

    int lcd_partial_calls;
    int lcd_frame_calls;
    int lcd_wait_calls;
    uint8_t lcd_last_bus;
    uint8_t lcd_last_pixels[64];
    uint32_t lcd_last_pixel_bytes;

    atomic_bool pcm_block_read;
    atomic_bool pcm_interruptible;
    atomic_bool pcm_aborted;
    atomic_int pcm_aborts;
    atomic_bool pcm_no_data;
    atomic_bool pcm_read_error;
    atomic_bool pcm_fail_resume;
    atomic_bool pcm_block_destroy;
    atomic_bool pcm_in_destroy;
    atomic_int pcm_pauses;
    atomic_int pcm_resumes;
    atomic_bool pcm_in_read;
    atomic_bool pcm_closed;
    atomic_int pcm_close_while_reading_faults;
    xiaotai_signal_t pcm_unblock_read;
    atomic_int pcm_reads;
    atomic_int pcm_read_seq;
    int pcm_writes;
    int pcm_record_closes;
    int pcm_record_destroys;
    int pcm_play_closes;
    int pcm_play_destroys;
    uint32_t pcm_last_rec_frame_size;
    uint32_t pcm_last_rec_pool_size;
    int pcm_last_rec_adc_gain;
    uint32_t pcm_last_play_frame_size;
    uint32_t pcm_last_play_pool_size;
    int aec_procs;
    int16_t aec_last_rate;
    int aec_ctrl_calls;
    bool aec_ctrl_seen[32];
    uint32_t aec_ctrl_val[32];
} m;

static void check_i2c_enter(uint32_t id)
{
    if (id < 4U) {
        if (atomic_exchange_explicit(&m.hw_i2c_active[id], true, memory_order_acq_rel)) {
            atomic_fetch_add_explicit(&m.i2c_overlap_faults, 1, memory_order_relaxed);
        }
    }
}

static void check_i2c_leave(uint32_t id)
{
    if (id < 4U) {
        atomic_store_explicit(&m.hw_i2c_active[id], false, memory_order_release);
    }
}

bk_err_t bk_i2c_init(i2c_id_t id, const i2c_config_t *cfg)
{
    (void)cfg;
    if (m.i2c_init_next_err != BK_OK) {
        const bk_err_t rc = m.i2c_init_next_err;
        m.i2c_init_next_err = BK_OK;
        return rc;
    }
    if ((uint32_t)id < 4U) {
        ++m.i2c_init_calls[id];
        m.i2c_hw_inited[id] = true;
    }
    return BK_OK;
}

bk_err_t bk_i2c_deinit(i2c_id_t id)
{
    if ((uint32_t)id < 4U) {
        ++m.i2c_deinit_calls[id];
        m.i2c_hw_inited[id] = false;
    }
    return BK_OK;
}

bk_err_t bk_i2c_master_write(i2c_id_t id, uint32_t dev_addr, const uint8_t *data,
                             uint32_t size, uint32_t timeout_ms)
{
    (void)dev_addr; (void)data; (void)size; (void)timeout_ms;
    /* Real BK7258 i2c_driver.c has s_i2c[SOC_I2C_UNIT_NUM=2]; id>=2 crashes OOB! */
    assert((uint32_t)id < 2U);
    check_i2c_enter((uint32_t)id);
    if (!m.i2c_hw_inited[id]) {
        check_i2c_leave((uint32_t)id);
        return BK_ERR_I2C_ID_NOT_INIT;
    }
    ++m.i2c_write_calls;
    xiaotai_delay_ms(2U);
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c_leave((uint32_t)id);
    return rc;
}

bk_err_t bk_i2c_master_read(i2c_id_t id, uint32_t dev_addr, uint8_t *data,
                            uint32_t size, uint32_t timeout_ms)
{
    (void)dev_addr; (void)timeout_ms;
    /* Real BK7258 i2c_driver.c has s_i2c[SOC_I2C_UNIT_NUM=2]; id>=2 crashes OOB! */
    assert((uint32_t)id < 2U);
    check_i2c_enter((uint32_t)id);
    if (!m.i2c_hw_inited[id]) {
        check_i2c_leave((uint32_t)id);
        return BK_ERR_I2C_ID_NOT_INIT;
    }
    ++m.i2c_read_calls;
    if (data && size) memset(data, 0x5A, size);
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c_leave((uint32_t)id);
    return rc;
}

bk_err_t bk_i2c_memory_write(i2c_id_t id, const i2c_mem_param_t *param)
{
    (void)param;
    check_i2c_enter((uint32_t)id);
    if ((uint32_t)id < 4U && !m.i2c_hw_inited[id]) {
        check_i2c_leave((uint32_t)id);
        return BK_ERR_I2C_ID_NOT_INIT;
    }
    ++m.i2c_mem_write_calls;
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c_leave((uint32_t)id);
    return rc;
}

bk_err_t bk_i2c_memory_read(i2c_id_t id, const i2c_mem_param_t *param)
{
    check_i2c_enter((uint32_t)id);
    if ((uint32_t)id < 4U && !m.i2c_hw_inited[id]) {
        check_i2c_leave((uint32_t)id);
        return BK_ERR_I2C_ID_NOT_INIT;
    }
    ++m.i2c_mem_read_calls;
    if (param && param->data && param->data_size) {
        memset(param->data, 0xA5, param->data_size);
    }
    const bk_err_t rc = m.i2c_next_err;
    m.i2c_next_err = BK_OK;
    check_i2c_leave((uint32_t)id);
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
bk_err_t bk_qspi_init_by_freq(qspi_id_t id, uint32_t clk_hz)
{
    assert(m.qspi_inited);
    assert((uint32_t)id < 2U);
    m.qspi_id_inited[id] = true;
    m.qspi_init_hz[id] = clk_hz;
    return BK_OK;
}
bk_err_t bk_qspi_deinit(qspi_id_t id)
{
    assert((uint32_t)id < 2U);
    m.qspi_id_inited[id] = false;
    ++m.qspi_deinit_calls[id];
    return BK_OK;
}
bk_err_t bk_qspi_write(qspi_id_t id, const void *data, uint32_t size)
{
    assert(m.qspi_inited && (uint32_t)id < 2U && m.qspi_id_inited[id]);
    assert(data != NULL && size > 0U && size <= 244U);
    if (m.gpio_levels[3] != 0U) m.qspi_cs_was_high_mid_xfer = true;
    ++m.qspi_write_calls;
    m.qspi_write_bytes += size;
    if (size > m.qspi_max_write_chunk) m.qspi_max_write_chunk = size;
    memcpy(m.qspi_staged, data, size);
    m.qspi_staged_len = size;
    return BK_OK;
}
bk_err_t bk_qspi_command(qspi_id_t id, const qspi_cmd_t *cmd)
{
    assert(m.qspi_inited && (uint32_t)id < 2U && m.qspi_id_inited[id]);
    assert(cmd != NULL);
    assert(cmd->device == QSPI_FLASH && cmd->work_mode == INDIRECT_MODE &&
           cmd->op == QSPI_WRITE && cmd->data_wire_mode == QSPI_1WIRE &&
           cmd->addr_len == 0U && cmd->data_len <= 244U);
    assert(cmd->data_len == m.qspi_staged_len);
    if (m.gpio_levels[3] != 0U) m.qspi_cs_was_high_mid_xfer = true;
    ++m.qspi_cmd_calls;
    if (m.qspi_wire_len < sizeof(m.qspi_wire_log)) {
        m.qspi_wire_log[m.qspi_wire_len++] = (uint8_t)(cmd->cmd & 0xFFU);
    }
    for (uint32_t i = 0U; i < cmd->data_len && m.qspi_wire_len < sizeof(m.qspi_wire_log); ++i) {
        m.qspi_wire_log[m.qspi_wire_len++] = m.qspi_staged[i];
    }
    m.spi_clocked_bytes += 1U + cmd->data_len;
    m.qspi_staged_len = 0U;
    return BK_OK;
}

bk_err_t gpio_dev_unmap(gpio_id_t id)
{
    if (m.gpio_unmap_next_err != BK_OK) {
        const bk_err_t rc = m.gpio_unmap_next_err;
        m.gpio_unmap_next_err = BK_OK;
        return rc;
    }
    if (id < 64U) ++m.gpio_unmap_calls[id];
    return BK_OK;
}
bk_err_t bk_gpio_enable_output(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_disable_output(gpio_id_t id)
{
    if (id < 64U) ++m.gpio_disable_output_calls[id];
    return BK_OK;
}
bk_err_t bk_gpio_enable_input(gpio_id_t id) { (void)id; return BK_OK; }
bk_err_t bk_gpio_disable_pull(gpio_id_t id)
{
    if (id < 64U) {
        ++m.gpio_disable_pull_calls[id];
        m.gpio_configs[id].pull_mode = GPIO_PULL_DISABLE;
    }
    return BK_OK;
}
bk_err_t bk_gpio_set_config(gpio_id_t id, const gpio_config_t *config)
{
    if (m.gpio_set_config_next_err != BK_OK) {
        const bk_err_t rc = m.gpio_set_config_next_err;
        m.gpio_set_config_next_err = BK_OK;
        return rc;
    }
    if (id < 64U && config) {
        ++m.gpio_set_config_calls[id];
        m.gpio_configs[id] = *config;
    }
    return BK_OK;
}
bk_err_t bk_gpio_set_output_high(gpio_id_t id)
{
    if (id < 64U) {
        m.gpio_levels[id] = 1U;
        ++m.gpio_high_calls[id];
        m.gpio_high_us[id] = xiaotai_time_us();
        m.gpio_high_seq[id] = ++m.gpio_seq;
    }
    return BK_OK;
}
bk_err_t bk_gpio_set_output_low(gpio_id_t id)
{
    if (id < 64U) {
        m.gpio_levels[id] = 0U;
        ++m.gpio_low_calls[id];
        m.gpio_low_us[id] = xiaotai_time_us();
        m.gpio_low_seq[id] = ++m.gpio_seq;
    }
    return BK_OK;
}
uint32_t bk_gpio_get_input(gpio_id_t id) { return id < 64U ? m.gpio_levels[id] : 0U; }
bk_err_t bk_gpio_set_interrupt_type(gpio_id_t id, gpio_int_type_t type)
{
    if (id < 64U) m.gpio_int_types[id] = type;
    return BK_OK;
}
bk_err_t bk_gpio_register_isr(gpio_id_t id, gpio_isr_t isr) { if (id < 64U) m.gpio_isrs[id] = isr; return BK_OK; }
bk_err_t bk_gpio_enable_interrupt(gpio_id_t id) { if (id < 64U) m.gpio_irq_enabled[id] = true; return BK_OK; }
bk_err_t bk_gpio_disable_interrupt(gpio_id_t id)
{
    if (id < 64U) {
        m.gpio_irq_enabled[id] = false;
        ++m.gpio_disable_irq_calls[id];
    }
    return BK_OK;
}

bk_err_t bk_pwm_init(pwm_chan_t ch, const pwm_init_config_t *cfg)
{
    m.pwm_last_channel = ch;
    ++m.pwm_init_calls;
    m.pwm_last_period = cfg->period_cycle;
    m.pwm_last_duty = cfg->duty_cycle;
    return BK_OK;
}
bk_err_t bk_pwm_start(pwm_chan_t ch)
{
    (void)ch;
    bk_err_t rc = m.next_pwm_start_err;
    m.next_pwm_start_err = BK_OK;
    return rc;
}
bk_err_t bk_pwm_stop(pwm_chan_t ch) { (void)ch; ++m.pwm_stop_calls; return BK_OK; }
bk_err_t bk_pwm_deinit(pwm_chan_t ch) { (void)ch; return BK_OK; }

bk_err_t bk_lcd_spi_partial_display(uint8_t id, lcd_display_area_t *area, uint8_t *pixels)
{
    ++m.lcd_partial_calls;
    m.lcd_last_bus = id;
    if (area && pixels) {
        const uint32_t w = (uint32_t)(area->x_end - area->x_start + 1U);
        const uint32_t h = (uint32_t)(area->y_end - area->y_start + 1U);
        const uint32_t bytes = w * h * 2U;
        m.lcd_last_pixel_bytes = bytes;
        if (bytes <= sizeof(m.lcd_last_pixels)) {
            memcpy(m.lcd_last_pixels, pixels, bytes);
        }
    }
    return BK_OK;
}
bk_err_t bk_lcd_spi_frame_display(uint8_t id, uint8_t *pixels, uint32_t size)
{
    (void)pixels;
    ++m.lcd_frame_calls;
    m.lcd_last_bus = id;
    m.lcd_last_pixel_bytes = size;
    return BK_OK;
}
bk_err_t bk_lcd_spi_wait_display_complete(qspi_id_t id)
{
    (void)id;
    ++m.lcd_wait_calls;
    return BK_OK;
}

static int s_dummy_cam_objs[8];
avdk_err_t bk_camera_dvp_ctlr_new(bk_camera_ctlr_handle_t *handle, bk_dvp_ctlr_config_t *cfg)
{
    m.cam_cbs = cfg->cbs;
    m.cam_last_i2c_id = cfg->config.i2c_config.id;
    m.cam_last_reset_pin = cfg->config.reset_pin;
    m.cam_ctlr_img_fmt = cfg->config.img_format;
    m.cam_ctlr_reserved_w = cfg->config.width;
    m.cam_hw_opened = false;
    const int idx = m.cam_new_calls % 8;
    ++m.cam_new_calls;
    *handle = &s_dummy_cam_objs[idx];
    return AVDK_ERR_OK;
}

/* Mirrors real bk_avdk_smp 398cab28 bk_dvp.c:1517 (calls bk_i2c_init on open). */
avdk_err_t bk_camera_open(bk_camera_ctlr_handle_t handle)
{
    m.cam_last_opened_handle = handle;
    if (m.cam_last_reset_pin < 64U) {
        m.cam_open_seen_reset_level = m.gpio_levels[m.cam_last_reset_pin];
        if (m.cam_sim_dvp_raise_reset) {
            (void)bk_gpio_set_output_high((gpio_id_t)m.cam_last_reset_pin);
        }
    }
    const uint32_t id = m.cam_last_i2c_id;
    check_i2c_enter(id);
    const i2c_config_t cfg = {.baud_rate = I2C_DEFAULT_BAUD_RATE, .addr_mode = I2C_ADDR_MODE_7BIT};
    (void)bk_i2c_init((i2c_id_t)id, &cfg);
    if (m.cam_block_open) {
        xiaotai_signal_give(&m.cam_in_open);
        (void)xiaotai_signal_take(&m.cam_resume_open, 2000U);
    }
    const avdk_err_t rc = m.cam_open_err;
    if (rc != AVDK_ERR_OK) {
        (void)bk_i2c_deinit((i2c_id_t)id);
    } else {
        m.cam_hw_opened = true;
    }
    check_i2c_leave(id);
    return rc;
}

/* Mirrors real bk_avdk_smp 398cab28 bk_dvp.c:379 (calls bk_i2c_deinit on close). */
avdk_err_t bk_camera_close(bk_camera_ctlr_handle_t handle)
{
    (void)handle;
    ++m.cam_close_calls;
    const uint32_t id = m.cam_last_i2c_id;
    check_i2c_enter(id);
    xiaotai_delay_ms(2U);
    const avdk_err_t rc = m.cam_close_err;
    if (rc == AVDK_ERR_OK) {
        m.cam_hw_opened = false;
        (void)bk_i2c_deinit((i2c_id_t)id);
    }
    check_i2c_leave(id);
    return rc;
}

avdk_err_t bk_camera_delete(bk_camera_ctlr_handle_t handle)
{
    (void)handle;
    ++m.cam_delete_calls;
    return AVDK_ERR_OK;
}

avdk_err_t bk_camera_ioctl(bk_camera_ctlr_handle_t handle, uint32_t cmd, void *arg)
{
    (void)handle;
    if (cmd == (uint32_t)DVP_IOCTL_CMD_SET_FRAME_CONFIG) {
        /* Mirrors real bk_camera_dvp_ctlr.c:85-99: must be called before open,
         * in IMAGE_H264 mode, with 640x480@FPS20 or 320x240@FPS15. */
        assert(!m.cam_hw_opened);
        assert(arg != NULL);
        ++m.cam_set_frame_cfg_calls;
        const bk_dvp_frame_config_t *frame = (const bk_dvp_frame_config_t *)arg;
        m.cam_last_frame_cfg = *frame;
        if (m.cam_set_frame_cfg_err != AVDK_ERR_OK) {
            const avdk_err_t err = m.cam_set_frame_cfg_err;
            m.cam_set_frame_cfg_err = AVDK_ERR_OK;
            return err;
        }
        const bool supported =
            (frame->width == 640U && frame->height == 480U && frame->fps == FPS20) ||
            (frame->width == 320U && frame->height == 240U && frame->fps == FPS15);
        if (!supported || frame->width > m.cam_ctlr_reserved_w || m.cam_ctlr_img_fmt != IMAGE_H264) {
            return AVDK_ERR_GENERIC;
        }
        return AVDK_ERR_OK;
    }
    if (cmd == (uint32_t)DVP_IOCTL_CMD_H264_IDR_RESET) ++m.cam_idr_calls;
    return AVDK_ERR_OK;
}

bk_err_t bk_h264_updata_encode_fps(uint32_t fps)
{
    /* Mirrors real h264_driver.c:660: H.264 driver is initialized inside bk_camera_open(). */
    assert(m.cam_hw_opened && m.cam_ctlr_img_fmt == IMAGE_H264);
    ++m.cam_h264_fps_calls;
    m.cam_last_h264_fps = fps;
    if (m.cam_h264_fps_next_err != BK_OK) {
        const bk_err_t rc = m.cam_h264_fps_next_err;
        m.cam_h264_fps_next_err = BK_OK;
        return rc;
    }
    return BK_OK;
}

frame_buffer_t *frame_buffer_encode_malloc(uint32_t size)
{
    frame_buffer_t *fb = (frame_buffer_t *)calloc(1U, sizeof(frame_buffer_t) + size + 32U);
    if (!fb) return NULL;
    fb->frame = (uint8_t *)(fb + 1);
    fb->size = size;
    fb->flag = 0x8338U;
    fb->frame_crc = 0x5AU;
    ++m.cam_encode_malloc_calls;
    ++m.cam_encode_outstanding;
    return fb;
}

void frame_buffer_encode_free(frame_buffer_t *frame)
{
    assert(frame != NULL);
    /* Catch double-free or mismatched pool frees (e.g. non-encode malloc). */
    assert(frame->flag == 0x8338U && frame->frame_crc == 0x5AU);
    frame->flag = 0xF00FU;
    ++m.cam_encode_free_calls;
    assert(m.cam_encode_outstanding > 0);
    --m.cam_encode_outstanding;
    free(frame);
}

struct audio_record { uint32_t rate; };
struct audio_play { uint32_t rate; };
static struct audio_record s_rec;
static struct audio_play s_play;

audio_record_t *audio_record_create(audio_record_type_t type, audio_record_cfg_t *cfg)
{
    (void)type;
    s_rec.rate = cfg->sampRate;
    m.pcm_last_rec_frame_size = cfg->frame_size;
    m.pcm_last_rec_pool_size = cfg->pool_size;
    m.pcm_last_rec_adc_gain = cfg->adc_gain;
    return &s_rec;
}
bk_err_t audio_record_open(audio_record_t *rec)
{
    (void)rec;
    atomic_store_explicit(&m.pcm_closed, false, memory_order_release);
    return BK_OK;
}
bk_err_t audio_record_close(audio_record_t *rec)
{
    (void)rec;
    if (atomic_load_explicit(&m.pcm_in_read, memory_order_acquire)) {
        atomic_fetch_add_explicit(&m.pcm_close_while_reading_faults, 1, memory_order_relaxed);
    }
    ++m.pcm_record_closes;
    atomic_store_explicit(&m.pcm_closed, true, memory_order_release);
    xiaotai_signal_give(&m.pcm_unblock_read);
    return BK_OK;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void)
{
    return &s_rec;
}

BaseType_t xTaskAbortDelay(TaskHandle_t task)
{
    assert(task == &s_rec && !atomic_load(&m.pcm_in_destroy));
    if (!atomic_load(&m.pcm_interruptible) || !atomic_load(&m.pcm_in_read)) return pdFALSE;
    /* Miss the first interrupt as if the task has not blocked yet. */
    if (atomic_fetch_add(&m.pcm_aborts, 1) == 0) return pdFALSE;
    atomic_store(&m.pcm_aborted, true);
    xiaotai_signal_give(&m.pcm_unblock_read);
    return pdTRUE;
}

bk_err_t audio_record_read_data(audio_record_t *rec, char *buf, uint32_t size)
{
    (void)rec;
    atomic_store_explicit(&m.pcm_in_read, true, memory_order_release);
    while (atomic_load_explicit(&m.pcm_block_read, memory_order_acquire) &&
           !atomic_load(&m.pcm_aborted) &&
           !atomic_load_explicit(&m.pcm_closed, memory_order_acquire)) {
        (void)xiaotai_signal_take(&m.pcm_unblock_read, 10U);
    }
    const bool no_data = atomic_load(&m.pcm_no_data);
    if (atomic_exchange(&m.pcm_aborted, false) || no_data || atomic_load(&m.pcm_read_error) ||
        atomic_load_explicit(&m.pcm_closed, memory_order_acquire)) {
        atomic_store_explicit(&m.pcm_in_read, false, memory_order_release);
        return no_data ? 0 : BK_FAIL;
    }
    const int seq = atomic_fetch_add_explicit(&m.pcm_read_seq, 1, memory_order_acq_rel) + 1;
    atomic_fetch_add_explicit(&m.pcm_reads, 1, memory_order_release);
    memset(buf, (uint8_t)(seq & 0xFF), size);
    atomic_store_explicit(&m.pcm_in_read, false, memory_order_release);
    xiaotai_delay_ms(1U);
    return (int)size;
}
bk_err_t audio_record_control(audio_record_t *rec, audio_record_ctl_t ctl)
{
    assert(rec == &s_rec && !atomic_load(&m.pcm_in_read) && !atomic_load(&m.pcm_closed));
    if (ctl == AUDIO_RECORD_PAUSE) {
        atomic_fetch_add(&m.pcm_pauses, 1);
    } else {
        assert(ctl == AUDIO_RECORD_RESUME);
        assert(atomic_fetch_add(&m.pcm_resumes, 1) < atomic_load(&m.pcm_pauses));
        if (atomic_load(&m.pcm_fail_resume)) return BK_FAIL;
        atomic_store(&m.pcm_block_read, false);
    }
    return BK_OK;
}
bk_err_t audio_record_destroy(audio_record_t *rec)
{
    /* Mirrors real 398cab28 audio_record.c:93: destroy calls close internally. */
    atomic_store(&m.pcm_in_destroy, true);
    while (atomic_load(&m.pcm_block_destroy)) xiaotai_delay_ms(1U);
    (void)audio_record_close(rec);
    atomic_store(&m.pcm_in_destroy, false);
    ++m.pcm_record_destroys;
    return BK_OK;
}

audio_play_t *audio_play_create(audio_play_type_t type, audio_play_cfg_t *cfg)
{
    (void)type;
    s_play.rate = cfg->sampRate;
    m.pcm_last_play_frame_size = cfg->frame_size;
    m.pcm_last_play_pool_size = cfg->pool_size;
    return &s_play;
}
bk_err_t audio_play_open(audio_play_t *play) { (void)play; return BK_OK; }
bk_err_t audio_play_close(audio_play_t *play) { (void)play; ++m.pcm_play_closes; return BK_OK; }
bk_err_t audio_play_write_data(audio_play_t *play, char *buf, uint32_t size)
{
    (void)play; (void)buf; (void)size;
    ++m.pcm_writes;
    return BK_OK;
}
bk_err_t audio_play_control(audio_play_t *play, audio_play_ctl_t ctl) { (void)play; (void)ctl; return BK_OK; }
bk_err_t audio_play_destroy(audio_play_t *play)
{
    (void)audio_play_close(play);
    ++m.pcm_play_destroys;
    return BK_OK;
}

uint32_t aec_size(uint32_t delay_max) { (void)delay_max; return 256U; }
void aec_init(AECContext *aec, int16_t sample_rate)
{
    (void)aec;
    m.aec_last_rate = sample_rate;
    m.aec_ctrl_calls = 0;
    memset(m.aec_ctrl_seen, 0, sizeof(m.aec_ctrl_seen));
    memset(m.aec_ctrl_val, 0, sizeof(m.aec_ctrl_val));
}
void aec_ctrl(AECContext *aec, uint32_t cmd, uint32_t arg)
{
    (void)aec;
    ++m.aec_ctrl_calls;
    if (cmd < 32U) {
        m.aec_ctrl_seen[cmd] = true;
        m.aec_ctrl_val[cmd] = arg;
    }
}
void aec_proc(AECContext *aec, int16_t *ref, int16_t *mic, int16_t *out)
{
    (void)aec;
    ++m.aec_procs;
    const int n = m.aec_last_rate == 16000 ? 320 : 160;
    for (int i = 0; i < n; ++i) {
        const int32_t diff = (int32_t)mic[i] - (int32_t)ref[i];
        out[i] = diff > INT16_MAX ? INT16_MAX : (diff < INT16_MIN ? INT16_MIN : (int16_t)diff);
    }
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
    /* Honest capability check: without a compiled default CA bundle, NETWORK
     * must advertise WIFI only and NOT over-claim TLS. */
    const xiaotai_chip_cap_t *net = xiaotai_chip_query(XIAOTAI_CHIP_NETWORK);
    assert(net != NULL);
    assert((net->features & XIAOTAI_CHIP_NETWORK_WIFI) != 0U);
    assert((net->features & XIAOTAI_CHIP_NETWORK_TLS) == 0U);
    /* Discovery 1.3, GPIO 1.1 with XIAOTAI_GPIO_PULL, and KV_RO absent on Beken. */
    const xiaotai_chip_cap_t *disc = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    assert(disc != NULL && disc->major == 1U && disc->minor >= 3U);
    const xiaotai_chip_cap_t *gpio_cap = xiaotai_chip_query(XIAOTAI_CHIP_GPIO);
    assert(gpio_cap != NULL && chip_check_cap(gpio_cap, XIAOTAI_CHIP_GPIO, 1U) == XIAOTAI_OK);
    assert((gpio_cap->features & XIAOTAI_GPIO_PULL) != 0U);
    assert(xiaotai_chip_query(XIAOTAI_CHIP_KV_RO) == NULL);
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

    /* BK7258 QSPI1 fast path pins (GPIO2 CLK / GPIO4 MOSI) belong exclusively to
     * controller ID 1; reject controller 0/2/3 without leaking reserved pins. */
    assert(bus_bk_route_spi(0U, 4, -1, 2) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_bk_route_spi(2U, 4, -1, 2) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_bk_route_spi(3U, 4, -1, 2) == XIAOTAI_ERR_INVALID_ARG);

    /* D4 transparent QSPI1 acceleration on GPIO2 (CLK) + GPIO4 (MOSI), write-only.
     * Verify bk_qspi_init_by_freq() init, <=244 B hardware FIFO chunking,
     * bk_qspi_command() trigger, continuous low CS across chunks, and deinit. */
    assert(bus_bk_route_spi(1U, 4, -1, 2) == XIAOTAI_OK);
    const xiaotai_spi_ops_t *spi = (const xiaotai_spi_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_SPI)->ops;
    xiaotai_spi_t *dev = NULL;
    assert(spi->open(1U, 3U, 0U, 40000000U, &dev) == XIAOTAI_OK && dev != NULL);
    assert(m.qspi_inited && m.qspi_id_inited[1] && m.qspi_init_hz[1] == 40000000U);
    assert(m.gpio_levels[3] == 1U); /* CS idle HIGH */

    /* 1-byte command: issues bk_qspi_command with data_len=0, no bk_qspi_write. */
    const uint8_t cmd_only = 0x2CU;
    const xiaotai_spi_segment_t seg1 = {.tx = &cmd_only, .rx = NULL, .bytes = 1U, .pulse_cs = 0U};
    m.qspi_wire_len = 0U;
    assert(spi->transfer(dev, &seg1, 1U, 100U) == XIAOTAI_OK);
    assert(m.qspi_write_calls == 0U && m.qspi_cmd_calls == 1U);
    assert(m.qspi_wire_len == 1U && m.qspi_wire_log[0] == 0x2CU);
    assert(m.gpio_levels[3] == 1U && !m.qspi_cs_was_high_mid_xfer);

    /* 6-byte short transfer (non-multiple-of-4 payload): 1 cmd + 5 FIFO bytes. */
    const uint8_t payload[6] = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF};
    const xiaotai_spi_segment_t seg6 = {.tx = payload, .rx = NULL, .bytes = sizeof(payload), .pulse_cs = 0U};
    m.qspi_wire_len = 0U;
    assert(spi->transfer(dev, &seg6, 1U, 100U) == XIAOTAI_OK);
    assert(m.qspi_write_calls == 1U && m.qspi_write_bytes == 5U && m.qspi_cmd_calls == 2U);
    assert(m.qspi_wire_len == sizeof(payload) && memcmp(m.qspi_wire_log, payload, sizeof(payload)) == 0);

    /* Large 4092-byte ST7789 pixel write (> 244 B hardware FIFO ceiling!):
     * Must split into 17 chunks (16 * 245 B + 1 * 172 B), NEVER calling
     * bk_qspi_write with size > 244 B, keeping CS low across all chunks,
     * and preserving every byte in exact order. */
    uint8_t big[4092];
    for (uint32_t i = 0U; i < sizeof(big); ++i) big[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
    const xiaotai_spi_segment_t seg_big = {.tx = big, .rx = NULL, .bytes = sizeof(big), .pulse_cs = 0U};
    m.qspi_wire_len = 0U;
    m.qspi_write_calls = 0U;
    m.qspi_write_bytes = 0U;
    m.qspi_cmd_calls = 0U;
    m.qspi_max_write_chunk = 0U;
    m.qspi_cs_was_high_mid_xfer = false;
    assert(spi->transfer(dev, &seg_big, 1U, 500U) == XIAOTAI_OK);
    assert(m.qspi_max_write_chunk == 244U);
    assert(m.qspi_cmd_calls == 17U && m.qspi_write_calls == 17U);
    assert(m.qspi_wire_len == sizeof(big) && memcmp(m.qspi_wire_log, big, sizeof(big)) == 0);
    assert(!m.qspi_cs_was_high_mid_xfer && m.gpio_levels[3] == 1U);

    assert(spi->close(dev) == XIAOTAI_OK);
    assert(!m.qspi_id_inited[1] && m.qspi_deinit_calls[1] == 1);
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

static void test_shared_i2c2_camera_mutex_errors_and_rollback(void)
{
    assert(xiaotai_signal_init(&m.cam_in_open) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&m.cam_resume_open) == XIAOTAI_OK);

    /* Route default SIM_I2C1 controller 2 (I2C_ID_2) to GPIO42 (SCL) / GPIO43 (SDA). */
    const uint32_t ctrl = BK_I2C_SIM_CONTROLLER_DEFAULT;
    assert(ctrl == 2U);
    assert(bus_bk_route_i2c(ctrl, 43, 42, BUS_BK_I2C_SINGLE_MASTER) == XIAOTAI_OK);
    const xiaotai_i2c_ops_t *i2c = (const xiaotai_i2c_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    const xiaotai_stream_ops_t *cam = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_CAMERA)->ops;

    xiaotai_i2c_t *touch_bus = NULL;
    assert(i2c->open(ctrl, 400000U, &touch_bus) == XIAOTAI_OK && touch_bus != NULL);
    assert(m.i2c_hw_inited[ctrl] && bk_i2c_shared_hw_refs(ctrl) == 1U);

    /* 1. Real 398cab28 I2C error codes map properly & release shared lock cleanly. */
    const uint8_t reg = 0x02U;
    uint8_t buf[4] = {0};
    m.i2c_next_err = BK_ERR_I2C_ACK_TIMEOUT;
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_ERR_INVALID_RESPONSE);
    m.i2c_next_err = BK_ERR_I2C_SCL_TIMEOUT;
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_ERR_TIMEOUT);
    m.i2c_next_err = BK_ERR_I2C_SM_BUS_BUSY;
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_ERR_BUSY);
    assert(bus_bk_i2c_shared_lock(ctrl, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(ctrl);

    /* 1b. P0-1 Simulated I2C (id=2 >= SOC_I2C_UNIT_NUM=2) safety:
     * - 1..2 byte reg read uses memory_read; write uses memory_write (NO master_write OOB!).
     * - Long-prefix write-then-read (n>2, m>0) and pure read (n==0, m>0) return NOT_SUPPORTED. */
    const uint8_t reg2[2] = {0x01U, 0x02U};
    const uint8_t wdata[3] = {0x10U, 0x20U, 0x30U};
    assert(i2c->transfer(touch_bus, 0x38U, reg2, 2U, buf, sizeof(buf), 100U) == XIAOTAI_OK);
    assert(i2c->transfer(touch_bus, 0x38U, wdata, sizeof(wdata), NULL, 0U, 100U) == XIAOTAI_OK);
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, NULL, 0U, 100U) == XIAOTAI_OK);
    assert(m.i2c_mem_write_calls == 2 && m.i2c_write_calls == 0 && m.i2c_read_calls == 0);
    assert(i2c->transfer(touch_bus, 0x38U, wdata, 3U, buf, 2U, 100U) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(i2c->transfer(touch_bus, 0x38U, NULL, 0U, buf, 4U, 100U) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(m.i2c_write_calls == 0 && m.i2c_read_calls == 0);

    /* Hardware I2C id=0 (< SOC_I2C_UNIT_NUM=2) still supports pure read & long prefix. */
    assert(bus_bk_route_i2c(0U, 21, 20, BUS_BK_I2C_SINGLE_MASTER) == XIAOTAI_OK);
    xiaotai_i2c_t *hw_bus = NULL;
    assert(i2c->open(0U, 100000U, &hw_bus) == XIAOTAI_OK && hw_bus != NULL);
    assert(i2c->transfer(hw_bus, 0x20U, NULL, 0U, buf, 2U, 100U) == XIAOTAI_OK);
    assert(i2c->transfer(hw_bus, 0x20U, wdata, 3U, buf, 2U, 100U) == XIAOTAI_OK);
    assert(m.i2c_write_calls == 1 && m.i2c_read_calls == 2);
    assert(i2c->close(hw_bus) == XIAOTAI_OK);

    /* 2. Camera open failure MUST release shared lock AND restore touch I2C controller 2! */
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
    assert(m.cam_last_i2c_id == 2U);
    assert(m.i2c_hw_inited[ctrl] && bk_i2c_shared_hw_refs(ctrl) == 1U);
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_OK);
    m.cam_open_err = AVDK_ERR_OK;

    /* 3. Deterministic concurrency test on controller 2 (SIM_I2C1): hold camera
     * inside bk_camera_open() while a concurrent touch I2C transfer contends. */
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

    const xiaotai_task_config_t i_tcfg = {
        .name = "i2c_contend", .entry = i2c_contender_task, .arg = &i2c_worker,
        .stack_bytes = 4096U, .stack = XIAOTAI_MEM_INTERNAL, .priority = 3U, .core = XIAOTAI_CORE_ANY,
    };
    assert(xiaotai_task_create(&i_tcfg, &i2c_task) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&i2c_worker.started, 1000U));
    xiaotai_delay_ms(20U);
    assert(!xiaotai_signal_take(&i2c_worker.finished, 0U));
    assert(atomic_load(&m.i2c_overlap_faults) == 0);

    m.cam_block_open = false;
    xiaotai_signal_give(&m.cam_resume_open);
    assert(xiaotai_signal_take(&cam_worker.done, 1000U));
    assert(xiaotai_signal_take(&i2c_worker.finished, 1000U));
    assert(cam_worker.err == XIAOTAI_OK && cam_worker.stream != NULL);
    assert(i2c_worker.result == XIAOTAI_OK);
    assert(atomic_load(&m.i2c_overlap_faults) == 0);
    assert(bk_i2c_shared_hw_refs(ctrl) == 2U);
    cam_stream = cam_worker.stream;

    xiaotai_signal_deinit(&i2c_worker.finished);
    xiaotai_signal_deinit(&i2c_worker.started);
    xiaotai_signal_deinit(&cam_worker.done);

    /* 4. Request H.264 IDR keyframe via DVP_IOCTL_CMD_H264_IDR_RESET. */
    assert(xiaotai_bk_camera_request_keyframe(cam_stream) == XIAOTAI_OK);
    assert(m.cam_idr_calls == 1);

    /* 5. Camera error frames (result!=0, length==0, length>size, format mismatch)
     * MUST be dropped and freed, NEVER delivered with capacity as length! */
    assert(m.cam_cbs != NULL && m.cam_cbs->malloc != NULL && m.cam_cbs->complete != NULL);
    frame_buffer_t *err_fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
    assert(err_fb != NULL);
    err_fb->length = 64U;
    m.cam_cbs->complete(IMAGE_H264, err_fb, -1); /* DVP_FRAME_ERR */

    frame_buffer_t *zero_fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
    assert(zero_fb != NULL && zero_fb->length == 0U);
    m.cam_cbs->complete(IMAGE_H264, zero_fb, 0); /* length == 0 */

    frame_buffer_t *over_fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
    assert(over_fb != NULL);
    over_fb->length = 256U; /* length > size */
    m.cam_cbs->complete(IMAGE_H264, over_fb, 0);

    frame_buffer_t *fmt_fb = m.cam_cbs->malloc(IMAGE_MJPEG, 128U);
    assert(fmt_fb != NULL);
    fmt_fb->length = 32U;
    m.cam_cbs->complete(IMAGE_MJPEG, fmt_fb, 0); /* wrong format */

    xiaotai_loan_t *loan = NULL;
    const uint8_t *fdata = NULL;
    xiaotai_buffer_t finfo = {.struct_size = sizeof(finfo)};
    assert(cam->acquire(cam_stream, &loan, &fdata, &finfo, 10U) == XIAOTAI_ERR_TIMEOUT);

    /* Deliver valid H.264 frame and verify exact length & BUSY while loaned. */
    frame_buffer_t *good_fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
    assert(good_fb != NULL);
    good_fb->frame[0] = 0x00; good_fb->frame[1] = 0x00; good_fb->frame[2] = 0x00;
    good_fb->frame[3] = 0x01; good_fb->frame[4] = 0x65;
    good_fb->length = 64U;
    m.cam_cbs->complete(IMAGE_H264, good_fb, 0);

    assert(cam->acquire(cam_stream, &loan, &fdata, &finfo, 100U) == XIAOTAI_OK);
    assert(loan != NULL && fdata != NULL && finfo.bytes == 64U && finfo.capacity == 128U);
    assert(cam->close(cam_stream, 0U) == XIAOTAI_ERR_BUSY);
    assert(cam->release(loan) == XIAOTAI_OK);

    /* 6. Camera close failure rollback:
     * MUST release shared mutex, keep hw_refs == 2 (NOT drop refcount!), and
     * roll back closing flag so stream remains usable and retry close works. */
    m.cam_close_err = AVDK_ERR_GENERIC;
    assert(cam->close(cam_stream, 100U) == XIAOTAI_FAIL);
    assert(bk_i2c_shared_hw_refs(ctrl) == 2U);
    assert(bus_bk_i2c_shared_lock(ctrl, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(ctrl);
    assert(xiaotai_bk_camera_request_keyframe(cam_stream) == XIAOTAI_OK);
    m.cam_close_err = AVDK_ERR_OK;

    /* 7. Successful camera close drops ref 2->1 and restores controller 2 for
     * the still-open touch I2C bus (since real bk_dvp.c called bk_i2c_deinit). */
    assert(cam->close(cam_stream, 100U) == XIAOTAI_OK);
    assert(bk_i2c_shared_hw_refs(ctrl) == 1U);
    assert(m.i2c_hw_inited[ctrl]);
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_OK);

    /* 8. P0-2 / P1-7 Camera close bus-restore failure MUST propagate error,
     * retain stream/lock/shared ref (docs/framework/chip-interface.md:57),
     * and allow retry close to complete bus restore cleanly without calling
     * bk_camera_close() twice or triggering UAF. */
    assert(cam->open(&cam_cfg, &cam_stream, &align) == XIAOTAI_OK && cam_stream != NULL);
    const int closes_before = m.cam_close_calls;
    m.i2c_init_next_err = BK_FAIL;
    assert(cam->close(cam_stream, 100U) == XIAOTAI_FAIL);
    assert(m.cam_close_calls == closes_before + 1);
    assert(bk_i2c_shared_hw_refs(ctrl) == 2U);
    assert(!m.i2c_hw_inited[ctrl]);
    assert(bus_bk_i2c_shared_lock(ctrl, 0U) == XIAOTAI_OK);
    bus_bk_i2c_shared_unlock(ctrl);

    /* Retry close: skips duplicate bk_camera_close(), restores controller 2,
     * drops ref 2->1, frees stream cleanly, and leaves touch I2C operational. */
    assert(cam->close(cam_stream, 100U) == XIAOTAI_OK);
    assert(m.cam_close_calls == closes_before + 1);
    assert(bk_i2c_shared_hw_refs(ctrl) == 1U);
    assert(m.i2c_hw_inited[ctrl]);
    assert(i2c->transfer(touch_bus, 0x38U, &reg, 1U, buf, sizeof(buf), 100U) == XIAOTAI_OK);

    /* Closing touch bus last deinitializes hardware cleanly. */
    assert(i2c->close(touch_bus) == XIAOTAI_OK);
    assert(bk_i2c_shared_hw_refs(ctrl) == 0U && !m.i2c_hw_inited[ctrl]);
    assert(atomic_load(&m.i2c_overlap_faults) == 0);

    xiaotai_signal_deinit(&m.cam_resume_open);
    xiaotai_signal_deinit(&m.cam_in_open);
}

static atomic_int s_gpio_irq_hits;
static atomic_uint s_gpio_last_level;
static xiaotai_signal_t s_gpio_irq_sig;
static void test_gpio_irq_cb(void *ctx, uint32_t level, uint64_t timestamp_us)
{
    (void)ctx; (void)timestamp_us;
    atomic_store_explicit(&s_gpio_last_level, level, memory_order_release);
    atomic_fetch_add_explicit(&s_gpio_irq_hits, 1, memory_order_release);
    xiaotai_signal_give(&s_gpio_irq_sig);
}

static void wait_for_pcm_read(void)
{
    for (unsigned i = 0; i < 500 && !atomic_load(&m.pcm_in_read); ++i) xiaotai_delay_ms(1U);
    assert(atomic_load(&m.pcm_in_read));
}

static void test_pcm_stalls(void)
{
    const xiaotai_stream_ops_t *pcm = xiaotai_chip_query(XIAOTAI_CHIP_PCM)->ops;
    xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = XIAOTAI_PCM_CAPTURE,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000U, .channels = 1U,
    };
    xiaotai_stream_t *mic = NULL;
    xiaotai_loan_t *loan = NULL;
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    const uint8_t *data = NULL;
    uint32_t align = 0;
    assert(xiaotai_signal_init(&m.pcm_unblock_read) == XIAOTAI_OK);
    atomic_store(&m.pcm_interruptible, true);
    atomic_store(&m.pcm_block_read, true);
    const int destroys = m.pcm_record_destroys;
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    wait_for_pcm_read();
    const int64_t start = xiaotai_time_us();
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);
    assert(xiaotai_time_us() - start < 500000 && atomic_load(&m.pcm_aborts) >= 2);
    assert(m.pcm_record_destroys == destroys + 1 && !atomic_load(&m.pcm_in_read));

    /* An SDK call that ignores every abort must surface a fault, retain the
     * recorder on close timeout, and allow a later close to finish. */
    atomic_store(&m.pcm_interruptible, false);
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    assert(pcm->acquire(mic, &loan, &data, &info, 1800U) == XIAOTAI_FAIL);
    assert(pcm->close(mic, 20U) == XIAOTAI_ERR_TIMEOUT);
    assert(m.pcm_record_destroys == destroys + 1);
    atomic_store(&m.pcm_interruptible, true);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);

    /* Only a successful DMA restart makes this blocked source produce frames. */
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    assert(pcm->acquire(mic, &loan, &data, &info, 2000U) == XIAOTAI_OK);
    assert(info.bytes == 640U && atomic_load(&m.pcm_resumes) == 1);
    assert(pcm->release(loan) == XIAOTAI_OK);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);

    /* Immediate read errors, then failed restarts: report a terminal error. */
    atomic_store(&m.pcm_read_error, true);
    atomic_store(&m.pcm_fail_resume, true);
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    assert(pcm->acquire(mic, &loan, &data, &info, 2000U) == XIAOTAI_FAIL);
    assert(atomic_load(&m.pcm_resumes) == 4);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);

    /* Stop during recovery backoff without spending the remaining retry budget. */
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    for (unsigned i = 0; i < 500 && atomic_load(&m.pcm_resumes) == 4; ++i) xiaotai_delay_ms(1U);
    assert(atomic_load(&m.pcm_resumes) == 5);
    assert(pcm->close(mic, 100U) == XIAOTAI_OK && atomic_load(&m.pcm_resumes) == 5);
    atomic_store(&m.pcm_fail_resume, false);

    /* A successful RESUME with no new bytes must not reset the retry limit. */
    atomic_store(&m.pcm_read_error, false);
    atomic_store(&m.pcm_no_data, true);
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    assert(pcm->acquire(mic, &loan, &data, &info, 2000U) == XIAOTAI_FAIL);
    assert(atomic_load(&m.pcm_resumes) == 8);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);
    atomic_store(&m.pcm_no_data, false);

    /* The SDK writer join inside destroy may itself stall. Keep ownership for retry. */
    atomic_store(&m.pcm_block_destroy, true);
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
    const int64_t join_start = xiaotai_time_us();
    assert(pcm->close(mic, XIAOTAI_WAIT_FOREVER) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - join_start < 1500000);
    assert(atomic_load(&m.pcm_in_destroy));
    assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_ERR_BUSY);
    atomic_store(&m.pcm_block_destroy, false);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);

    atomic_store(&m.pcm_block_read, true);
    for (unsigned i = 0; i < 100; ++i) {
        cfg.rate_hz = (i & 1) ? 8000U : 16000U;
        assert(pcm->open(&cfg, &mic, &align) == XIAOTAI_OK);
        if (i & 2) wait_for_pcm_read();
        assert(pcm->close(mic, 500U) == XIAOTAI_OK);
    }
    assert(m.pcm_record_destroys == destroys + 107);
    assert(!atomic_load(&m.pcm_close_while_reading_faults));
    xiaotai_signal_deinit(&m.pcm_unblock_read);
}

static void test_gpio_dual_edge_pwm_display_pcm_codec(void)
{
    /* GPIO dual-edge (RISING | FALLING) arms opposite edge and flips in ISR. */
    assert(xiaotai_signal_init(&s_gpio_irq_sig) == XIAOTAI_OK);
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    xiaotai_gpio_t *pin = NULL;
    m.gpio_levels[7] = 1U; /* idle HIGH */
    assert(gpio->open(7U, XIAOTAI_GPIO_INPUT, 0U, 100U, &pin) == XIAOTAI_OK && pin != NULL);
    assert(gpio->subscribe(pin, XIAOTAI_GPIO_RISING | XIAOTAI_GPIO_FALLING,
                           XIAOTAI_GPIO_TASK, test_gpio_irq_cb, NULL) == XIAOTAI_OK);
    assert(m.gpio_isrs[7] != NULL && m.gpio_irq_enabled[7]);
    assert(m.gpio_int_types[7] == GPIO_INT_TYPE_FALLING_EDGE);

    /* Press (falling edge -> pin LOW): ISR must flip armed edge to RISING. */
    m.gpio_levels[7] = 0U;
    m.gpio_isrs[7](7U);
    assert(xiaotai_signal_take(&s_gpio_irq_sig, 1000U));
    assert(atomic_load(&s_gpio_irq_hits) == 1 && atomic_load(&s_gpio_last_level) == 0U);
    assert(m.gpio_int_types[7] == GPIO_INT_TYPE_RISING_EDGE);

    /* Release (rising edge -> pin HIGH): ISR must flip armed edge back to FALLING. */
    m.gpio_levels[7] = 1U;
    m.gpio_isrs[7](7U);
    assert(xiaotai_signal_take(&s_gpio_irq_sig, 1000U));
    assert(atomic_load(&s_gpio_irq_hits) == 2 && atomic_load(&s_gpio_last_level) == 1U);
    assert(m.gpio_int_types[7] == GPIO_INT_TYPE_FALLING_EDGE);

    assert(gpio->unsubscribe(pin, 100U) == XIAOTAI_OK);
    assert(gpio->close(pin) == XIAOTAI_OK);
    xiaotai_signal_deinit(&s_gpio_irq_sig);

    /* GPIO 1.1 input bias (NO_PULL / PULL_UP / PULL_DOWN), validation, virtual
     * pin rejection, unavailable pin rejection, rollback, and write/IRQ rules. */
    xiaotai_gpio_t *sent = (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU;
    assert(gpio->open(8U, XIAOTAI_GPIO_INPUT_PULL_UP, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(8U, XIAOTAI_GPIO_INPUT_NO_PULL, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(8U, XIAOTAI_GPIO_INPUT_PULL_DOWN, 1U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(8U, 5U, 0U, 100U, &sent) == XIAOTAI_ERR_INVALID_ARG &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(0x80000000U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(56U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    assert(gpio->open(56U, XIAOTAI_GPIO_INPUT, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_FOUND &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);

    /* Unavailable pin (BK_ERR_GPIO_CHAN_ID) and config failure rollback cleanly. */
    m.gpio_unmap_next_err = BK_ERR_GPIO_CHAN_ID;
    assert(gpio->open(9U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    const int unmap_before = m.gpio_unmap_calls[9];
    const int dis_irq_before = m.gpio_disable_irq_calls[9];
    const int dis_pull_before = m.gpio_disable_pull_calls[9];
    const int dis_out_before = m.gpio_disable_output_calls[9];
    m.gpio_set_config_next_err = BK_ERR_GPIO_INVALID_MODE;
    assert(gpio->open(9U, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0U, 100U, &sent) == XIAOTAI_ERR_NOT_SUPPORTED &&
           sent == (xiaotai_gpio_t *)(uintptr_t)0xDEADBEEFU);
    /* P2: Rollback matches bus_pin_reset (disable irq/pull/output + unmap) and frees reservation. */
    assert(m.gpio_unmap_calls[9] == unmap_before + 2);
    assert(m.gpio_disable_irq_calls[9] == dis_irq_before + 1);
    assert(m.gpio_disable_pull_calls[9] == dis_pull_before + 1);
    assert(m.gpio_disable_output_calls[9] == dis_out_before + 1);

    /* NO_PULL, PULL_UP, PULL_DOWN configure io_mode/pull_mode/func_mode together. */
    static const struct { uint32_t dir; gpio_pull_mode_t pull; } pull_cases[] = {
        {XIAOTAI_GPIO_INPUT_NO_PULL, GPIO_PULL_DISABLE},
        {XIAOTAI_GPIO_INPUT_PULL_UP, GPIO_PULL_UP_EN},
        {XIAOTAI_GPIO_INPUT_PULL_DOWN, GPIO_PULL_DOWN_EN},
    };
    for (size_t i = 0U; i < sizeof(pull_cases) / sizeof(pull_cases[0]); ++i) {
        xiaotai_gpio_t *p = NULL;
        assert(gpio->open(9U, pull_cases[i].dir, 0U, 100U, &p) == XIAOTAI_OK && p != NULL);
        assert(m.gpio_configs[9].io_mode == GPIO_INPUT_ENABLE);
        assert(m.gpio_configs[9].pull_mode == pull_cases[i].pull);
        assert(m.gpio_configs[9].func_mode == GPIO_SECOND_FUNC_DISABLE);
        assert(gpio->write(p, 1U, 0U) == XIAOTAI_ERR_INVALID_STATE);
        uint32_t lvl = 2U;
        m.gpio_levels[9] = 1U;
        assert(gpio->read(p, &lvl, 0U) == XIAOTAI_OK && lvl == 1U);
        const int dis_before = m.gpio_disable_pull_calls[9];
        assert(gpio->close(p) == XIAOTAI_OK);
        assert(m.gpio_disable_pull_calls[9] == dis_before + 1);
    }

    /* Pull-up input supports TASK edge subscription. */
    assert(xiaotai_signal_init(&s_gpio_irq_sig) == XIAOTAI_OK);
    atomic_store(&s_gpio_irq_hits, 0);
    m.gpio_levels[10] = 1U;
    xiaotai_gpio_t *btn = NULL;
    assert(gpio->open(10U, XIAOTAI_GPIO_INPUT_PULL_UP, 0U, 100U, &btn) == XIAOTAI_OK && btn != NULL);
    assert(gpio->subscribe(btn, XIAOTAI_GPIO_FALLING, XIAOTAI_GPIO_TASK, test_gpio_irq_cb, NULL) == XIAOTAI_OK);
    m.gpio_levels[10] = 0U;
    m.gpio_isrs[10](10U);
    assert(xiaotai_signal_take(&s_gpio_irq_sig, 1000U));
    assert(atomic_load(&s_gpio_irq_hits) == 1 && atomic_load(&s_gpio_last_level) == 0U);
    assert(gpio->unsubscribe(btn, 100U) == XIAOTAI_OK);
    assert(gpio->close(btn) == XIAOTAI_OK);
    xiaotai_signal_deinit(&s_gpio_irq_sig);

    /* PWM quantization + non-endpoint rejection. */
    const xiaotai_pwm_ops_t *pwm = (const xiaotai_pwm_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_t *ch = NULL;
    assert(pwm->open(25U, &ch) == XIAOTAI_OK && ch != NULL);
    uint32_t actual_hz = 0U, actual_ppm = 0U;
    assert(pwm->set(ch, 1000U, 500000U, &actual_hz, &actual_ppm) == XIAOTAI_OK);
    assert(actual_hz == 1000U && actual_ppm == 500000U);
    assert(m.pwm_last_channel == 5);
    xiaotai_pwm_t *second = NULL;
    assert(pwm->open(24, &second) == XIAOTAI_ERR_BUSY);
    assert(pwm->set(ch, 40000U, 1U, &actual_hz, &actual_ppm) == XIAOTAI_ERR_NOT_SUPPORTED);
    m.gpio_levels[25] = 1U;
    assert(pwm->close(ch) == XIAOTAI_OK);
    assert(m.gpio_levels[25] == 0U); /* bus_wave_stop drives LOW per chip-interface.md:105 */
    const xiaotai_pwm_config_ops_t *ext = xiaotai_chip_query(XIAOTAI_CHIP_PWM)->ops;
    xiaotai_pwm_config_t config = {.active_low = 1, .explicit_route = 1, .channel = 2};
    assert(ext->open_config(25, &config, &ch) == XIAOTAI_ERR_NOT_SUPPORTED);
    config.channel = 12;
    assert(ext->open_config(25, &config, &ch) == XIAOTAI_ERR_NOT_FOUND);
    config.timer = 5;
    config.channel = 11;
    assert(ext->open_config(25, &config, &ch) == XIAOTAI_ERR_NOT_FOUND);
    assert(!ext->open_config(37, &config, &ch));
    assert(!pwm->set(ch, 1000, 0, &actual_hz, &actual_ppm) && m.pwm_last_channel == 11);
    assert(!ext->close_at(ch, 0));
    config.timer = 2;
    config.channel = 5;
    assert(!ext->open_config(25, &config, &ch) && m.gpio_levels[25] == 1);
    assert(!pwm->set(ch, 1000, 250000, &actual_hz, &actual_ppm));
    assert(actual_ppm == 250000 && m.pwm_last_duty == 19500);
    m.next_pwm_start_err = BK_FAIL;
    assert(pwm->set(ch, 2000, 500000, &actual_hz, &actual_ppm) != XIAOTAI_OK);
    assert(actual_hz == 1000 && actual_ppm == 250000);
    assert(m.pwm_last_period == 26000 && m.pwm_last_duty == 19500);
    assert(!pwm->set(ch, 1000, 0, &actual_hz, &actual_ppm) && m.pwm_last_duty == 26000);
    assert(!pwm->set(ch, 1000, 1000000, &actual_hz, &actual_ppm) && !m.pwm_last_duty);
    m.gpio_unmap_next_err = BK_FAIL;
    int stops = m.pwm_stop_calls;
    assert(ext->close_at(ch, 1) != XIAOTAI_OK && m.pwm_stop_calls == stops);
    assert(!pwm->close(ch) && m.gpio_levels[25] == 1);

    /* Display: overflow rejection, stride rejection, and strided REGION packing
     * with reusable per-stream XIAOTAI_MEM_DMA buffer (grow + OOM rollback + close free). */
    xiaotai_mem_host_ledger_start();
    const int64_t disp_outstanding_before = xiaotai_mem_host_outstanding();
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

    /* Coordinate addition integer overflow MUST be rejected (not wrap to 0!). */
    uint8_t strided[32] = {0};
    xiaotai_job_t *job = NULL;
    const xiaotai_buffer_t ovf_x = {
        .struct_size = sizeof(ovf_x), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .x = UINT32_MAX, .y = 0U, .width = 2U, .height = 1U,
    };
    assert(disp->submit(d0, strided, &ovf_x, NULL, NULL, 0U, &job) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_buffer_t ovf_y = {
        .struct_size = sizeof(ovf_y), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .x = 0U, .y = UINT32_MAX, .width = 2U, .height = 2U,
    };
    assert(disp->submit(d0, strided, &ovf_y, NULL, NULL, 0U, &job) == XIAOTAI_ERR_INVALID_ARG);

    /* Stride smaller than row_bytes MUST be rejected. */
    const xiaotai_buffer_t bad_stride = {
        .struct_size = sizeof(bad_stride), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .stride = 4U, .x = 0U, .y = 0U, .width = 4U, .height = 2U,
    };
    assert(disp->submit(d0, strided, &bad_stride, NULL, NULL, 0U, &job) == XIAOTAI_ERR_INVALID_ARG);

    /* Valid strided 4x2 region (row_bytes=8, stride=16): row 0 = 0xAA, padding = 0x00, row 1 = 0xBB. */
    memset(strided, 0x00, sizeof(strided));
    memset(strided + 0, 0xAA, 8U);
    memset(strided + 16, 0xBB, 8U);
    const xiaotai_buffer_t d0_info = {
        .struct_size = sizeof(d0_info), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .stride = 16U, .x = 10U, .y = 20U, .width = 4U, .height = 2U,
    };
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 99U;
    const uint32_t allocs_before_first = xiaotai_mem_host_allocations();
    assert(disp->submit(d0, strided, &d0_info, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0U);
    assert(m.lcd_partial_calls == 1 && m.lcd_last_bus == 1U && m.lcd_last_pixel_bytes == 16U);
    for (int i = 0; i < 8; ++i) assert(m.lcd_last_pixels[i] == 0xAA);
    for (int i = 8; i < 16; ++i) assert(m.lcd_last_pixels[i] == 0xBB);
    /* First strided submit allocates one XIAOTAI_MEM_DMA packing buffer (16 B). */
    assert(xiaotai_mem_host_allocations() == allocs_before_first + 1U);

    /* Second same-size strided submit and smaller strided submit MUST reuse the same DMA buffer (0 allocs). */
    memset(strided + 0, 0xCC, 8U);
    memset(strided + 16, 0xDD, 8U);
    assert(disp->submit(d0, strided, &d0_info, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocs_before_first + 1U);
    for (int i = 0; i < 8; ++i) assert(m.lcd_last_pixels[i] == 0xCC);
    for (int i = 8; i < 16; ++i) assert(m.lcd_last_pixels[i] == 0xDD);

    const xiaotai_buffer_t d0_small = {
        .struct_size = sizeof(d0_small), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .stride = 16U, .x = 0U, .y = 0U, .width = 2U, .height = 2U,
    };
    assert(disp->submit(d0, strided, &d0_small, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocs_before_first + 1U);

    /* Growth OOM MUST fail cleanly without losing the existing 16 B DMA buffer. */
    uint8_t strided_big[128];
    memset(strided_big, 0x00, sizeof(strided_big));
    for (uint32_t r = 0U; r < 4U; ++r) memset(strided_big + r * 32U, (int)(0x30U + r), 16U);
    const xiaotai_buffer_t d0_big = {
        .struct_size = sizeof(d0_big), .capacity = sizeof(strided_big), .bytes = sizeof(strided_big),
        .stride = 32U, .x = 0U, .y = 0U, .width = 8U, .height = 4U,
    };
    const int64_t outstanding_with_16b = xiaotai_mem_host_outstanding();
    xiaotai_mem_host_fail_nth(1U);
    assert(disp->submit(d0, strided_big, &d0_big, NULL, NULL, 0U, &job) == XIAOTAI_ERR_NO_MEM);
    assert(xiaotai_mem_host_outstanding() == outstanding_with_16b);
    const uint32_t allocs_after_oom = xiaotai_mem_host_allocations();
    assert(disp->submit(d0, strided, &d0_info, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocs_after_oom);

    /* Larger strided submit grows DMA buffer once, frees old 16 B, and reuses 64 B on repeat. */
    assert(disp->submit(d0, strided_big, &d0_big, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocs_after_oom + 1U);
    assert(xiaotai_mem_host_outstanding() == outstanding_with_16b);
    assert(m.lcd_last_pixel_bytes == 64U);
    for (uint32_t r = 0U; r < 4U; ++r) {
        for (uint32_t c = 0U; c < 16U; ++c) {
            assert(m.lcd_last_pixels[r * 16U + c] == (uint8_t)(0x30U + r));
        }
    }
    /* Confirm ledger records the cached 64 B buffer as XIAOTAI_MEM_DMA. */
    xiaotai_mem_host_ledger_entry_t entries[128];
    size_t entry_count = 0U;
    assert(xiaotai_mem_host_ledger_snapshot(entries, 128U, &entry_count));
    bool saw_dma_64 = false;
    for (size_t i = 0U; i < entry_count; ++i) {
        if (!entries[i].task && entries[i].kind == XIAOTAI_MEM_DMA && entries[i].bytes == 64U) {
            saw_dma_64 = true;
            break;
        }
    }
    assert(saw_dma_64);
    assert(disp->submit(d0, strided_big, &d0_big, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(disp->close(d0, 0U) == XIAOTAI_ERR_BUSY);
    assert(disp->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(xiaotai_mem_host_allocations() == allocs_after_oom + 1U);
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
    /* Zero leaks after closing both display streams (cached DMA pack_buf freed). */
    assert(xiaotai_mem_host_outstanding() == disp_outstanding_before);
    free(eye);

    /* PCM capture (16 kHz): MUST honor timeout_ms when mic has no data yet! */
    assert(xiaotai_signal_init(&m.pcm_unblock_read) == XIAOTAI_OK);
    atomic_store_explicit(&m.pcm_block_read, true, memory_order_release);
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
    /* Aligned with 2.1 xiaotai_onboard_audio.c: 10 ms DMA block (320 B @ 16 kHz),
     * 40 ms pool (1280 B), adc_gain=0x2d, and bk_pcm_cap stack in XIAOTAI_MEM_BULK. */
    assert(m.pcm_last_rec_frame_size == 320U);
    assert(m.pcm_last_rec_pool_size == 1280U);
    assert(m.pcm_last_rec_adc_gain == 0x2d);
    {
        xiaotai_mem_host_ledger_entry_t pcm_entries[128];
        size_t pcm_count = 0U;
        assert(xiaotai_mem_host_ledger_snapshot(pcm_entries, 128U, &pcm_count));
        bool saw_cap_bulk_stack = false;
        unsigned bulk_slots = 0U;
        for (size_t i = 0U; i < pcm_count; ++i) {
            if (pcm_entries[i].task && strcmp(pcm_entries[i].name, "bk_pcm_cap") == 0) {
                assert(pcm_entries[i].kind == XIAOTAI_MEM_BULK);
                saw_cap_bulk_stack = true;
            }
            if (!pcm_entries[i].task && pcm_entries[i].kind == XIAOTAI_MEM_BULK &&
                pcm_entries[i].bytes == 640U) {
                ++bulk_slots;
            }
        }
        assert(saw_cap_bulk_stack);
        assert(bulk_slots >= 4U);
    }
    assert(pcm->open(&spk_cfg, &spk, &align) == XIAOTAI_OK);
    assert(m.pcm_last_play_frame_size == 160U);
    assert(m.pcm_last_play_pool_size == 640U);

    xiaotai_loan_t *mloan = NULL;
    const uint8_t *mdata = NULL;
    xiaotai_buffer_t minfo = {.struct_size = sizeof(minfo)};
    assert(pcm->acquire(mic, &mloan, &mdata, &minfo, 0U) == XIAOTAI_ERR_TIMEOUT);
    const int64_t t0 = xiaotai_time_us();
    assert(pcm->acquire(mic, &mloan, &mdata, &minfo, 25U) == XIAOTAI_ERR_TIMEOUT);
    const int64_t dt_ms = (xiaotai_time_us() - t0) / 1000;
    assert(dt_ms >= 15 && dt_ms < 500);

    /* P1-4 Full-pool policy (docs/framework/chip-interface.md:128):
     * Let capture worker produce >= 6 tagged frames while caller holds off
     * acquire(). The 3-slot pool fills with frames [1, 2, 3], and newer frames
     * (4, 5, 6+) MUST be dropped into discard_buf rather than evicting [1, 2, 3]. */
    atomic_store_explicit(&m.pcm_read_seq, 0, memory_order_release);
    atomic_store_explicit(&m.pcm_reads, 0, memory_order_release);
    atomic_store_explicit(&m.pcm_block_read, false, memory_order_release);
    xiaotai_signal_give(&m.pcm_unblock_read);
    for (int w = 0; w < 200 && atomic_load_explicit(&m.pcm_reads, memory_order_acquire) < 6; ++w) {
        xiaotai_delay_ms(2U);
    }
    assert(atomic_load_explicit(&m.pcm_reads, memory_order_acquire) >= 6);
    atomic_store_explicit(&m.pcm_block_read, true, memory_order_release);
    while (!atomic_load_explicit(&m.pcm_in_read, memory_order_acquire)) {
        xiaotai_delay_ms(2U);
    }
    for (uint8_t expect_seq = 1U; expect_seq <= 3U; ++expect_seq) {
        assert(pcm->acquire(mic, &mloan, &mdata, &minfo, 500U) == XIAOTAI_OK && minfo.bytes == 640U);
        assert(mdata[0] == expect_seq && mdata[639] == expect_seq);
        assert(pcm->release(mloan) == XIAOTAI_OK);
    }

    /* P0-1 PCM close-before-join / exit-signal UAF & repeated timeout retry:
     * Worker is blocked inside audio_record_read_data(). Multiple timed-out
     * close() calls MUST retain cap_exited, audio_record, and stream intact! */
    const int64_t tc0 = xiaotai_time_us();
    assert(pcm->close(mic, 30U) == XIAOTAI_ERR_TIMEOUT);
    const int64_t tcdt = (xiaotai_time_us() - tc0) / 1000;
    assert(tcdt >= 20 && tcdt < 500);
    assert(pcm->close(mic, 10U) == XIAOTAI_ERR_TIMEOUT);
    assert(m.pcm_record_destroys == 0 && m.pcm_record_closes == 0);
    assert(atomic_load(&m.pcm_close_while_reading_faults) == 0);

    /* Unblock reader so worker gives cap_exited & exits; retry close -> OK. */
    atomic_store_explicit(&m.pcm_block_read, false, memory_order_release);
    xiaotai_signal_give(&m.pcm_unblock_read);
    assert(pcm->close(mic, 500U) == XIAOTAI_OK);
    assert(m.pcm_record_destroys == 1 && m.pcm_record_closes == 1);
    assert(atomic_load(&m.pcm_close_while_reading_faults) == 0);

    /* Exercise close/exit-signal interleaving across rapid open/close cycles. */
    for (int iter = 0; iter < 5; ++iter) {
        assert(pcm->open(&mic_cfg, &mic, &align) == XIAOTAI_OK);
        if (iter & 1) xiaotai_delay_ms(2U);
        assert(pcm->close(mic, 500U) == XIAOTAI_OK);
    }
    assert(m.pcm_record_destroys == 6 && m.pcm_record_closes == 6);
    assert(atomic_load(&m.pcm_close_while_reading_faults) == 0);

    int16_t spk_pcm[160] = {0};
    const xiaotai_buffer_t sinfo = {.struct_size = sizeof(sinfo), .capacity = sizeof(spk_pcm), .bytes = sizeof(spk_pcm)};
    assert(pcm->submit(spk, (const uint8_t *)spk_pcm, &sinfo, NULL, NULL, 0U, &job) == XIAOTAI_OK);
    assert(pcm->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK);
    assert(pcm->close(spk, 100U) == XIAOTAI_OK && m.pcm_play_destroys == 1 && m.pcm_play_closes == 1);
    xiaotai_signal_deinit(&m.pcm_unblock_read);

    /* Codec AEC (16 kHz, 320 samples): verify the software-reference profile
     * and silent reference bypass (< 16 passthrough, >= 16 including INT16_MIN invokes aec_proc). */
    const xiaotai_stream_ops_t *codec = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_CODEC)->ops;
    xiaotai_stream_t *aec = NULL;
    const xiaotai_stream_config_t aec_cfg = {
        .struct_size = sizeof(aec_cfg), .endpoint = 0U, .mode = XIAOTAI_CODEC_AEC,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = 16000U, .channels = 1U,
    };
    m.aec_procs = 0;
    assert(codec->open(&aec_cfg, &aec, &align) == XIAOTAI_OK);
    /* BK-AVDK 398cab28 aec_algorithm.c ranges. Keep headroom below the
     * old 50/30 echo settings without reducing the output level. */
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_FLAGS] && m.aec_ctrl_val[AEC_CTRL_CMD_SET_FLAGS] == 0x1fU);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_MIC_DELAY] && m.aec_ctrl_val[AEC_CTRL_CMD_SET_MIC_DELAY] == 211U);
    const uint32_t depth = m.aec_ctrl_val[AEC_CTRL_CMD_SET_EC_DEPTH];
    const uint32_t ceiling = m.aec_ctrl_val[AEC_CTRL_CMD_SET_TxRxThr];
    const uint32_t floor = m.aec_ctrl_val[AEC_CTRL_CMD_SET_TxRxFlr];
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_EC_DEPTH] && depth >= 1U && depth <= 40U);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_TxRxThr] && ceiling >= 10U && ceiling <= 20U);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_TxRxFlr] && floor >= 1U && floor <= 10U && floor < ceiling);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_REF_SCALE] && m.aec_ctrl_val[AEC_CTRL_CMD_SET_REF_SCALE] <= 2U);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_VOL] && m.aec_ctrl_val[AEC_CTRL_CMD_SET_VOL] == 14U);
    const uint32_t ns = m.aec_ctrl_val[AEC_CTRL_CMD_SET_NS_LEVEL];
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_NS_LEVEL] && ns >= 1U && ns <= 8U);
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_NS_PARA] && m.aec_ctrl_val[AEC_CTRL_CMD_SET_NS_PARA] <= 2U);
    const uint32_t drc = m.aec_ctrl_val[AEC_CTRL_CMD_SET_DRC];
    assert(m.aec_ctrl_seen[AEC_CTRL_CMD_SET_DRC] && drc >= 0x15U && drc <= 0x1fU);

    int16_t in_mic[320], in_ref[320], out_aec[320];
    const xiaotai_buffer_t ainfo = {.struct_size = sizeof(ainfo), .capacity = sizeof(in_mic), .bytes = sizeof(in_mic)};
    /* Silent reference (peak == 15 < 16): bypass aec_proc and pass mic straight through. */
    for (int i = 0; i < 320; ++i) { in_mic[i] = 1234; in_ref[i] = (i & 1) ? -15 : 15; }
    assert(codec->submit(aec, (const uint8_t *)in_mic, &ainfo, (const uint8_t *)in_ref,
                         (uint8_t *)out_aec, sizeof(out_aec), &job) == XIAOTAI_OK);
    assert(codec->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == sizeof(out_aec));
    assert(m.aec_procs == 0 && out_aec[0] == 1234 && out_aec[319] == 1234);

    /* Active reference (peak == 16): invoke aec_proc. */
    for (int i = 0; i < 320; ++i) { in_mic[i] = 100; in_ref[i] = 0; }
    in_ref[17] = -16;
    assert(codec->submit(aec, (const uint8_t *)in_mic, &ainfo, (const uint8_t *)in_ref,
                         (uint8_t *)out_aec, sizeof(out_aec), &job) == XIAOTAI_OK);
    assert(codec->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == sizeof(out_aec));
    assert(m.aec_procs == 1 && out_aec[0] == 100 && out_aec[17] == 116);

    /* INT16_MIN reference sample: safe int32_t abs (no UB) triggers aec_proc. */
    for (int i = 0; i < 320; ++i) { in_mic[i] = 10; in_ref[i] = 0; }
    in_ref[319] = INT16_MIN;
    assert(codec->submit(aec, (const uint8_t *)in_mic, &ainfo, (const uint8_t *)in_ref,
                         (uint8_t *)out_aec, sizeof(out_aec), &job) == XIAOTAI_OK);
    assert(codec->wait(job, 100U, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == sizeof(out_aec));
    assert(m.aec_procs == 2 && out_aec[319] == INT16_MAX);
    assert(codec->close(aec, 100U) == XIAOTAI_OK);
}

static void test_camera_2_1_alignment(void)
{
    const xiaotai_stream_ops_t *cam = (const xiaotai_stream_ops_t *)xiaotai_chip_query(XIAOTAI_CHIP_CAMERA)->ops;
    assert(cam != NULL);

    /* Configure exact mgkfb-bk7258 camera pins: power=GPIO49, shared_power=GPIO52.
     * Start with GPIO52 LOW to verify cam_open() powers the shared rail independently
     * without relying on display open side effects. */
    const xiaotai_bk_camera_pins_t mgkfb_pins = {
        .sccb_controller = BK_I2C_SIM_CONTROLLER_DEFAULT,
        .scl_pin = 42,
        .sda_pin = 43,
        .pwdn_pin = -1,
        .reset_pin = 28,
        .power_pin = 49,
        .shared_power_pin = 52,
    };
    assert(xiaotai_bk_camera_set_pins(0U, &mgkfb_pins) == XIAOTAI_OK);
    m.gpio_levels[52] = 0U;
    m.gpio_levels[49] = 0U;
    m.gpio_high_calls[52] = 0;
    m.gpio_low_calls[52] = 0;
    m.gpio_high_calls[49] = 0;
    m.gpio_low_calls[49] = 0;
    m.cam_set_frame_cfg_calls = 0;
    m.cam_h264_fps_calls = 0;
    m.cam_last_h264_fps = 0U;
    m.cam_encode_malloc_calls = 0;
    m.cam_encode_free_calls = 0;
    assert(m.cam_encode_outstanding == 0);

    /* 1. H.264 640x480 open: DVP_IOCTL_CMD_SET_FRAME_CONFIG (640x480@FPS20),
     * shared_power_pin=52 & power_pin=49 asserted HIGH, bk_h264_updata_encode_fps(20). */
    const xiaotai_stream_config_t h264_vga = {
        .struct_size = sizeof(h264_vga),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_H264,
        .width = 640U,
        .height = 480U,
    };
    xiaotai_stream_t *s = NULL;
    uint32_t align = 0U;
    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.cam_set_frame_cfg_calls == 1);
    assert(m.cam_last_frame_cfg.width == 640U && m.cam_last_frame_cfg.height == 480U &&
           m.cam_last_frame_cfg.fps == FPS20);
    assert(m.cam_h264_fps_calls == 1 && m.cam_last_h264_fps == 20U);
    assert(m.gpio_levels[52] == 1U && m.gpio_high_calls[52] >= 1 && m.gpio_low_calls[52] == 0);
    assert(m.gpio_levels[49] == 1U && m.gpio_high_calls[49] >= 1);

    /* 2. Queue depth 4 + frame_buffer_encode_malloc / frame_buffer_encode_free:
     * Push 5 valid frames while caller holds off acquire(). Slots 1..4 stay queued
     * in FIFO order; 5th overflows and is freed immediately via frame_buffer_encode_free. */
    for (uint8_t idx = 1U; idx <= 5U; ++idx) {
        frame_buffer_t *fb = m.cam_cbs->malloc(IMAGE_H264, 128U);
        assert(fb != NULL);
        fb->frame[0] = 0x00; fb->frame[1] = 0x00; fb->frame[2] = 0x00;
        fb->frame[3] = 0x01; fb->frame[4] = idx == 1U ? 0x65U : 0x41U;
        fb->frame[5] = idx;
        fb->length = 64U;
        m.cam_cbs->complete(IMAGE_H264, fb, 0);
    }
    assert(m.cam_encode_malloc_calls == 5);
    assert(m.cam_encode_free_calls == 1);
    assert(m.cam_encode_outstanding == 4);

    /* Acquire and release frames 1 & 2 in strict FIFO order. */
    for (uint8_t expect = 1U; expect <= 2U; ++expect) {
        xiaotai_loan_t *loan = NULL;
        const uint8_t *fdata = NULL;
        xiaotai_buffer_t finfo = {.struct_size = sizeof(finfo)};
        assert(cam->acquire(s, &loan, &fdata, &finfo, 50U) == XIAOTAI_OK);
        assert(finfo.bytes == 64U && fdata[5] == expect);
        assert(cam->release(loan) == XIAOTAI_OK);
    }
    assert(m.cam_encode_free_calls == 3);
    assert(m.cam_encode_outstanding == 2);

    /* Close with frames 3 & 4 still queued: close drains & frees them cleanly,
     * drops power_pin=49 LOW, and MUST NOT pull shared_power_pin=52 LOW! */
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.cam_encode_free_calls == 5 && m.cam_encode_outstanding == 0);
    assert(m.gpio_levels[49] == 0U && m.gpio_low_calls[49] >= 1);
    assert(m.gpio_levels[52] == 1U && m.gpio_low_calls[52] == 0);

    /* 3. H.264 320x240 open: selects FPS15 & bk_h264_updata_encode_fps(15). */
    const xiaotai_stream_config_t h264_qvga = {
        .struct_size = sizeof(h264_qvga),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_H264,
        .width = 320U,
        .height = 240U,
    };
    assert(cam->open(&h264_qvga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.cam_set_frame_cfg_calls == 2);
    assert(m.cam_last_frame_cfg.width == 320U && m.cam_last_frame_cfg.height == 240U &&
           m.cam_last_frame_cfg.fps == FPS15);
    assert(m.cam_h264_fps_calls == 2 && m.cam_last_h264_fps == 15U);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.gpio_levels[52] == 1U && m.gpio_low_calls[52] == 0);

    /* 4. DVP_IOCTL_CMD_SET_FRAME_CONFIG failure returns INVALID_ARG cleanly. */
    m.cam_set_frame_cfg_err = AVDK_ERR_GENERIC;
    s = NULL;
    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_ERR_INVALID_ARG && s == NULL);
    assert(m.gpio_levels[52] == 1U && m.gpio_low_calls[52] == 0);

    /* 5. Open failure rollback pulls power_pin=49 LOW but keeps shared_power_pin=52 HIGH. */
    m.cam_open_err = AVDK_ERR_GENERIC;
    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_FAIL && s == NULL);
    m.cam_open_err = AVDK_ERR_OK;
    assert(m.gpio_levels[49] == 0U);
    assert(m.gpio_levels[52] == 1U && m.gpio_low_calls[52] == 0);

    /* 6. Non-H.264 (JPEG) open must NOT call SET_FRAME_CONFIG or bk_h264_updata_encode_fps,
     * while still using matched frame_buffer_encode_malloc / frame_buffer_encode_free. */
    const int set_cfg_before_jpeg = m.cam_set_frame_cfg_calls;
    const int h264_fps_before_jpeg = m.cam_h264_fps_calls;
    const xiaotai_stream_config_t jpeg_vga = {
        .struct_size = sizeof(jpeg_vga),
        .endpoint = 0U,
        .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_JPEG,
        .width = 640U,
        .height = 480U,
    };
    assert(cam->open(&jpeg_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.cam_set_frame_cfg_calls == set_cfg_before_jpeg);
    assert(m.cam_h264_fps_calls == h264_fps_before_jpeg);
    frame_buffer_t *jfb = m.cam_cbs->malloc(IMAGE_MJPEG, 128U);
    assert(jfb != NULL);
    jfb->length = 32U;
    m.cam_cbs->complete(IMAGE_MJPEG, jfb, 0);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.cam_encode_outstanding == 0);

    /* 7. Boot-time DVP reservation & handle reuse (Issue #163 P0-1):
     * xiaotai_bk_camera_reserve(0U) creates the 40 KiB H.264 controller once;
     * repeated open/close cycles (640x480@20fps, 320x240@15fps, open error rollback)
     * MUST reuse the exact same handle and NEVER call bk_camera_delete() or recreate it. */
    const int new_before_reserve = m.cam_new_calls;
    const int del_before_reserve = m.cam_delete_calls;
    assert(xiaotai_bk_camera_reserve(0U) == XIAOTAI_OK);
    assert(m.cam_new_calls == new_before_reserve + 1);
    assert(m.cam_delete_calls == del_before_reserve);
    /* Second reserve call is idempotent. */
    assert(xiaotai_bk_camera_reserve(0U) == XIAOTAI_OK);
    assert(m.cam_new_calls == new_before_reserve + 1);

    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    const bk_camera_ctlr_handle_t reserved_h = m.cam_last_opened_handle;
    assert(reserved_h != NULL);
    assert(m.cam_new_calls == new_before_reserve + 1);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.cam_delete_calls == del_before_reserve);

    /* Open failure on reserved handle MUST NOT destroy the reserved handle. */
    m.cam_open_err = AVDK_ERR_GENERIC;
    assert(cam->open(&h264_qvga, &s, &align) == XIAOTAI_FAIL && s == NULL);
    m.cam_open_err = AVDK_ERR_OK;
    assert(m.cam_delete_calls == del_before_reserve);
    assert(m.cam_new_calls == new_before_reserve + 1);

    /* Subsequent 320x240@FPS15 & 640x480@FPS20 opens reuse the exact same handle. */
    assert(cam->open(&h264_qvga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.cam_last_opened_handle == reserved_h);
    assert(m.cam_new_calls == new_before_reserve + 1);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.cam_delete_calls == del_before_reserve);

    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.cam_last_opened_handle == reserved_h);
    assert(m.cam_new_calls == new_before_reserve + 1);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.cam_delete_calls == del_before_reserve);

    xiaotai_bk_camera_test_reset();
    assert(m.cam_delete_calls == del_before_reserve + 1);

    /* 8. GC2145 DVP re-open hardware sequencing (reset_pin held LOW across power-on,
     * and pulled LOW >= 20ms BEFORE cutting power_pin on close & open-failure rollback;
     * invalid reset_pin=-1 skipped safely). */
    assert(xiaotai_bk_camera_set_pins(0U, &mgkfb_pins) == XIAOTAI_OK);
    m.gpio_levels[28] = 1U;
    m.gpio_levels[49] = 0U;
    m.gpio_low_calls[28] = 0;
    m.gpio_high_calls[28] = 0;
    m.gpio_low_calls[49] = 0;
    m.gpio_high_calls[49] = 0;
    m.gpio_seq = 0U;
    m.gpio_low_seq[28] = 0U;
    m.gpio_high_seq[49] = 0U;
    m.gpio_low_seq[49] = 0U;
    m.cam_open_seen_reset_level = 99U;
    m.cam_sim_dvp_raise_reset = true;

    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    /* reset_pin=28 MUST be driven LOW BEFORE power_pin=49 goes HIGH, and remain LOW on bk_camera_open() entry. */
    assert(m.gpio_low_calls[28] >= 1 && m.gpio_low_seq[28] > 0U && m.gpio_high_seq[49] > m.gpio_low_seq[28]);
    assert(m.cam_open_seen_reset_level == 0U);
    assert(m.gpio_levels[28] == 1U); /* simulated dvp_sensor_reset released reset HIGH */

    /* On cam_close(): reset_pin=28 MUST be pulled LOW >= 20ms BEFORE power_pin=49 drops LOW. */
    m.gpio_low_seq[28] = 0U;
    m.gpio_low_seq[49] = 0U;
    m.gpio_low_us[28] = 0;
    m.gpio_low_us[49] = 0;
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.gpio_levels[28] == 0U && m.gpio_levels[49] == 0U);
    assert(m.gpio_low_seq[28] > 0U && m.gpio_low_seq[49] > m.gpio_low_seq[28]);
    assert((m.gpio_low_us[49] - m.gpio_low_us[28]) >= 18000LL);

    /* On open-failure rollback (even after dvp_sensor_reset raised reset_pin HIGH):
     * reset_pin=28 MUST be pulled LOW before power_pin=49 drops LOW! */
    m.gpio_low_seq[28] = 0U;
    m.gpio_low_seq[49] = 0U;
    m.cam_open_err = AVDK_ERR_GENERIC;
    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_FAIL && s == NULL);
    m.cam_open_err = AVDK_ERR_OK;
    assert(m.gpio_levels[28] == 0U && m.gpio_levels[49] == 0U);
    assert(m.gpio_low_seq[28] > 0U && m.gpio_low_seq[49] > m.gpio_low_seq[28]);
    m.cam_sim_dvp_raise_reset = false;

    /* Board without reset_pin (reset_pin=-1): safely skipped without touching pin 28/41. */
    const xiaotai_bk_camera_pins_t no_reset_pins = {
        .sccb_controller = BK_I2C_SIM_CONTROLLER_DEFAULT,
        .scl_pin = 42,
        .sda_pin = 43,
        .pwdn_pin = -1,
        .reset_pin = -1,
        .power_pin = 49,
        .shared_power_pin = -1,
    };
    assert(xiaotai_bk_camera_set_pins(0U, &no_reset_pins) == XIAOTAI_OK);
    const int low28_before = m.gpio_low_calls[28];
    const int low41_before = m.gpio_low_calls[41];
    assert(cam->open(&h264_vga, &s, &align) == XIAOTAI_OK && s != NULL);
    assert(m.gpio_levels[49] == 1U);
    assert(cam->close(s, 100U) == XIAOTAI_OK);
    assert(m.gpio_levels[49] == 0U);
    assert(m.gpio_low_calls[28] == low28_before && m.gpio_low_calls[41] == low41_before);

    /* Restore default camera pin config. */
    const xiaotai_bk_camera_pins_t default_pins = {
        .sccb_controller = BK_I2C_SIM_CONTROLLER_DEFAULT,
        .scl_pin = 42,
        .sda_pin = 43,
        .pwdn_pin = 40,
        .reset_pin = 41,
        .power_pin = -1,
        .shared_power_pin = -1,
    };
    assert(xiaotai_bk_camera_set_pins(0U, &default_pins) == XIAOTAI_OK);
}

int main(void)
{
    test_capabilities();
    test_spi_and_d4_qspi1();
    test_shared_i2c2_camera_mutex_errors_and_rollback();
    test_camera_2_1_alignment();
    test_gpio_dual_edge_pwm_display_pcm_codec();
    test_pcm_stalls();
    pins_bk_test_shutdown();
    xiaotai_bk_camera_test_reset();
    bk_i2c_shared_test_reset();
    puts("port_beken_chip_bus: ok");
    return 0;
}
