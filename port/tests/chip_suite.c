// SPDX-License-Identifier: MIT
#include "chip_suite.h"
#include "xiaotai/port/coprocessor.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/spi.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/kv_ro.h"
#include "xiaotai/port/hash.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/ota.h"
#include "xiaotai/port/sleep.h"
#include "xiaotai/port/ble_provision.h"
#include "xiaotai/port/kws.h"
#include "xiaotai/port/audio_ready.h"
#include "xiaotai/port/touch.h"
#include "xiaotai/port/tensor.h"
#include <stddef.h>

static uint32_t capture_modes(uint32_t id)
{
    if (id == XIAOTAI_CHIP_PCM) return XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_REFERENCE;
    if (id == XIAOTAI_CHIP_CAMERA) return XIAOTAI_CAMERA_CAPTURE;
    return 0;
}

static uint32_t submit_modes(uint32_t id)
{
    if (id == XIAOTAI_CHIP_PCM) return XIAOTAI_PCM_PLAYBACK;
    if (id == XIAOTAI_CHIP_DISPLAY) return XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION;
    if (id == XIAOTAI_CHIP_CODEC)
        return XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_DECODE |
               XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_DECODE |
               XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_DENOISE | XIAOTAI_CODEC_ROTATE90_COVER;
    return 0;
}

#define NEED(condition) do { if (!(condition)) return XIAOTAI_ERR_NOT_SUPPORTED; } while (0)
#define LOAD(type) \
    if (cap->ops_size < sizeof(type)) return XIAOTAI_ERR_INVALID_SIZE; \
    const type *ops = (const type *)cap->ops

xiaotai_err_t chip_check_cap(const xiaotai_chip_cap_t *cap, uint32_t id, uint32_t minor)
{
    NEED(cap);
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    /* Test vector for the v1 prefix common to these families. */
    NEED(cap->id == id && cap->major == 1 && cap->minor >= minor);
    const uint32_t bits = cap->features;
    if (id <= XIAOTAI_CHIP_MQTT) {
        NEED(!cap->limit && !cap->ops && !cap->ops_size);
        if (id == XIAOTAI_CHIP_NETWORK)
            NEED(bits & (XIAOTAI_CHIP_NETWORK_WIFI | XIAOTAI_CHIP_NETWORK_WIRED |
                         XIAOTAI_CHIP_NETWORK_TLS));
        if (id == XIAOTAI_CHIP_STORAGE)
            NEED(bits & (XIAOTAI_CHIP_STORAGE_KV | XIAOTAI_CHIP_STORAGE_FLASH));
        return XIAOTAI_OK;
    }
    NEED(cap->ops);
    if (id != XIAOTAI_CHIP_GPIO && id != XIAOTAI_CHIP_SLEEP) NEED(cap->limit);
    switch (id) {
    case XIAOTAI_CHIP_COPROCESSOR: {
        LOAD(xiaotai_coprocessor_ops_t);
        NEED((bits & XIAOTAI_COPROCESSOR_IDENTITY) && ops->wait_ready && ops->identify);
        break;
    }
    case XIAOTAI_CHIP_CACHE: {
        LOAD(xiaotai_cache_ops_t);
        NEED((bits & XIAOTAI_CACHE_BULK) && !(cap->limit & (cap->limit - 1U)));
        NEED(ops->clean && ops->invalidate);
        break;
    }
    case XIAOTAI_CHIP_HASH: {
        LOAD(xiaotai_hash_ops_t);
        NEED((bits & XIAOTAI_HASH_SHA256) && ops->begin && ops->update && ops->finish && ops->abort);
        break;
    }
    case XIAOTAI_CHIP_KV_RO: {
        LOAD(xiaotai_kv_ro_ops_t);
        NEED(ops->get_str);
        break;
    }
    case XIAOTAI_CHIP_I2C: {
        if (bits & XIAOTAI_I2C_SHARED) {
            NEED(cap->minor >= 1U);
            LOAD(xiaotai_i2c_shared_ops_t);
            NEED(ops->base.open && ops->base.transfer && ops->base.close &&
                 ops->open_config && ops->probe && ops->open_device &&
                 ops->release_cached && ops->recover);
            break;
        }
        LOAD(xiaotai_i2c_ops_t);
        NEED(ops->open && ops->transfer && ops->close);
        break;
    }
    case XIAOTAI_CHIP_SPI: {
        if (bits & XIAOTAI_SPI_PANEL) {
            NEED(cap->minor >= 1U);
            LOAD(xiaotai_spi_panel_ops_t);
            NEED(ops->base.open && ops->base.transfer && ops->base.close &&
                 ops->open_panel && ops->control && ops->init && ops->binding &&
                 ops->submit && ops->wait && ops->cancel && ops->close_panel);
            break;
        }
        LOAD(xiaotai_spi_ops_t);
        NEED(ops->open && ops->transfer && ops->close);
        break;
    }
    case XIAOTAI_CHIP_DSI: {
        LOAD(xiaotai_dsi_ops_t);
        NEED(ops->open && ops->write_dcs && ops->close);
        break;
    }
    case XIAOTAI_CHIP_PWM: {
        LOAD(xiaotai_pwm_ops_t);
        NEED(ops->open && ops->set && ops->close);
        if (bits & XIAOTAI_PWM_CONFIG) {
            NEED(cap->minor >= 1U);
            LOAD(xiaotai_pwm_config_ops_t);
            NEED(ops->open_config && ops->close_at);
        }
        break;
    }
    case XIAOTAI_CHIP_GPIO: {
        LOAD(xiaotai_gpio_ops_t);
        NEED(ops->open && ops->read && ops->write && ops->close);
        if (bits & XIAOTAI_GPIO_PULL) NEED(cap->minor >= 1U);
        if (bits & (XIAOTAI_GPIO_ISR | XIAOTAI_GPIO_TASK))
            NEED(ops->subscribe && ops->unsubscribe);
        if (bits & XIAOTAI_GPIO_VIRTUAL)
            NEED(cap->limit && ops->bind && ops->unbind);
        else NEED(!cap->limit);
        break;
    }
    case XIAOTAI_CHIP_BLE_PROVISION: {
        LOAD(xiaotai_ble_provision_ops_t);
        NEED(ops->open && ops->receive && ops->reply && ops->close);
        break;
    }
    case XIAOTAI_CHIP_KWS: {
        LOAD(xiaotai_kws_ops_t);
        NEED(ops->start && ops->stop);
        break;
    }
    case XIAOTAI_CHIP_AUDIO_READY: {
        LOAD(xiaotai_audio_ready_ops_t);
        NEED(bits & (XIAOTAI_AUDIO_READY_CAPTURE | XIAOTAI_AUDIO_READY_PLAYBACK |
                     XIAOTAI_AUDIO_READY_WORKERS | XIAOTAI_AUDIO_READY_MEMORY));
        NEED(ops->snapshot && ops->watch && ops->unwatch);
        break;
    }
    case XIAOTAI_CHIP_OTA: {
        LOAD(xiaotai_ota_ops_t);
        NEED(ops->begin && ops->write && ops->verify && ops->stage && ops->abort && ops->state);
        if (bits & XIAOTAI_OTA_ROLLBACK) NEED(ops->confirm && ops->rollback);
        if (bits & XIAOTAI_OTA_SLOT_BYTES) {
            NEED(cap->minor >= 1U);
            if (cap->ops_size < sizeof(xiaotai_ota_slot_ops_t)) return XIAOTAI_ERR_INVALID_SIZE;
            NEED(((const xiaotai_ota_slot_ops_t *)cap->ops)->slot_bytes);
        }
        if (bits & XIAOTAI_OTA_OBSERVE) {
            NEED(cap->minor >= 2U);
            if (cap->ops_size < sizeof(xiaotai_ota_observe_ops_t)) return XIAOTAI_ERR_INVALID_SIZE;
            NEED(((const xiaotai_ota_observe_ops_t *)cap->ops)->observe);
        }
        break;
    }
    case XIAOTAI_CHIP_TENSOR: {
        LOAD(xiaotai_tensor_ops_t);
        NEED(ops->open && ops->run && ops->close);
        break;
    }
    case XIAOTAI_CHIP_TOUCH: {
        LOAD(xiaotai_touch_ops_t);
        NEED((bits & XIAOTAI_TOUCH_SINGLE) && ops->poll);
        break;
    }
    case XIAOTAI_CHIP_SLEEP: {
        LOAD(xiaotai_sleep_ops_t);
        NEED(!cap->limit && (bits & (XIAOTAI_SLEEP_TIMER | XIAOTAI_SLEEP_PIN)));
        NEED(ops->query && ops->configure);
        break;
    }
    default: {
        const uint32_t capture = bits & capture_modes(id);
        const uint32_t submit = bits & submit_modes(id);
        NEED(capture || submit);
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_ROTATE90_COVER))
            NEED(cap->minor >= 1U);
        LOAD(xiaotai_stream_ops_t);
        NEED(ops->open && ops->close);
        if (capture) NEED(ops->acquire && ops->release);
        if (submit) NEED(ops->submit && ops->wait && ops->cancel);
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT))
            NEED(cap->minor >= 5U && (bits & XIAOTAI_CODEC_JPEG_ENCODE));
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT))
            NEED(cap->minor >= 5U && (bits & XIAOTAI_CODEC_H264_CONFIG));
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_H264_CONFIG)) {
            NEED(cap->minor >= 4U && (bits & XIAOTAI_CODEC_H264_ENCODE));
            LOAD(xiaotai_codec_h264_ops_t);
            NEED(ops->open_h264 && ops->submit_h264);
        }
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_AEC_CONFIG)) {
            NEED(cap->minor >= 3U && (bits & XIAOTAI_CODEC_AEC));
            LOAD(xiaotai_codec_aec_ops_t);
            NEED(ops->open_aec);
        }
        if (id == XIAOTAI_CHIP_CODEC && (bits & XIAOTAI_CODEC_JPEG_QUALITY)) {
            NEED(cap->minor >= 2U && (bits & XIAOTAI_CODEC_JPEG_ENCODE));
            LOAD(xiaotai_codec_jpeg_ops_t);
            NEED(ops->open_jpeg);
        }
        if (id == XIAOTAI_CHIP_PCM &&
            (bits & (XIAOTAI_PCM_VOLUME | XIAOTAI_PCM_DISCARD | XIAOTAI_PCM_OBSERVATION))) {
            NEED(cap->minor >= 1U);
            LOAD(xiaotai_pcm_control_ops_t);
            if (bits & XIAOTAI_PCM_VOLUME) NEED(submit && ops->set_volume);
            if (bits & XIAOTAI_PCM_DISCARD) NEED(submit && ops->discard);
            if (bits & XIAOTAI_PCM_OBSERVATION) NEED((bits & XIAOTAI_PCM_CAPTURE) && ops->observe);
        }
        if (id == XIAOTAI_CHIP_PCM &&
            (bits & (XIAOTAI_PCM_DUPLEX | XIAOTAI_PCM_TDM4 |
                     XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP))) {
            const uint32_t required = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_DUPLEX;
            NEED(cap->minor >= 2U && (bits & required) == required);
            NEED(cap->limit >= ((bits & XIAOTAI_PCM_TDM4) ? 8U : 4U));
            LOAD(xiaotai_pcm_duplex_ops_t);
            NEED(ops->open_duplex && ops->open_capture && ops->status);
            if (bits & (XIAOTAI_PCM_EXTERNAL_ADC | XIAOTAI_PCM_EXTERNAL_AMP))
                NEED((bits & XIAOTAI_PCM_TDM4) && ops->bind_device && ops->start_device);
            if (bits & XIAOTAI_PCM_EXTERNAL_ADC) NEED(ops->set_gain);
            if (bits & XIAOTAI_PCM_EXTERNAL_AMP) NEED((bits & XIAOTAI_PCM_VOLUME) && ops->set_amp);
        }
        /* Exact encoder sizes require capture (checked above) and keyframe control. */
        if (id == XIAOTAI_CHIP_CAMERA &&
            (bits & (XIAOTAI_CAMERA_ENC_1280X720 | XIAOTAI_CAMERA_ENC_960X720 |
                     XIAOTAI_CAMERA_ENC_720X960)))
            NEED(cap->minor >= 3U && (bits & XIAOTAI_CAMERA_KEYFRAME));
        if (id == XIAOTAI_CHIP_CAMERA && (bits & XIAOTAI_CAMERA_KEYFRAME)) {
            NEED(cap->minor >= 2U);
            LOAD(xiaotai_camera_control_ops_t);
            NEED(ops->request_keyframe && ops->is_keyframe);
        }
        if (id == XIAOTAI_CHIP_CAMERA && (bits & XIAOTAI_CAMERA_CSI_QUEUE)) {
            NEED(cap->minor >= 4U && (bits & XIAOTAI_CAMERA_CAPTURE));
            LOAD(xiaotai_camera_csi_ops_t);
            NEED(ops->prepare_csi && ops->open_csi && ops->start_csi && ops->csi_info);
        }
        if (id == XIAOTAI_CHIP_CAMERA && (bits & XIAOTAI_CAMERA_DVP_CAPTURE)) {
            NEED(cap->minor >= 5U && (bits & XIAOTAI_CAMERA_CAPTURE));
            LOAD(xiaotai_camera_dvp_ops_t);
            NEED(ops->open_dvp);
        }
        if (id == XIAOTAI_CHIP_DISPLAY && (bits & XIAOTAI_DISPLAY_BACKLIGHT)) {
            NEED(cap->minor >= 2U);
            LOAD(xiaotai_display_control_ops_t);
            NEED(ops->set_backlight);
        }
        break;
    }
    }
    return XIAOTAI_OK;
}

#define CHECK(expr) do { if (!(expr)) return __LINE__; } while (0)

int chip_check_spi(const xiaotai_chip_cap_t *cap, const chip_spi_fixture_t *f)
{
    CHECK(chip_check_cap(cap, XIAOTAI_CHIP_SPI, 0) == XIAOTAI_OK);
    CHECK(f && f->select_external && f->clocked_bytes && cap->limit >= 3);
    const xiaotai_spi_ops_t *ops = (const xiaotai_spi_ops_t *)cap->ops;
    xiaotai_spi_t *bus = NULL, *other = NULL;
    const uint8_t byte = 0;
    xiaotai_spi_segment_t segments[] = {{&byte, NULL, 1, 0}, {&byte, NULL, 1, 1},
                                        {&byte, NULL, 1, 0}};
    CHECK(ops->open(f->controller, f->native_cs, 0, f->hz, &bus) == XIAOTAI_OK && bus);
    CHECK(ops->open(f->controller, XIAOTAI_SPI_CS_EXTERNAL, 0, f->hz, &other) == XIAOTAI_ERR_BUSY);
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_OK);
    segments[0].pulse_cs = 2;
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_ERR_INVALID_ARG);
    segments[0].pulse_cs = 0;
    segments[2].pulse_cs = 1;
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(ops->close(bus) == XIAOTAI_OK);
    bus = NULL;
    CHECK(ops->open(f->controller, XIAOTAI_SPI_CS_EXTERNAL, 0, f->hz, &bus) == XIAOTAI_OK && bus);
    CHECK(ops->open(f->controller, f->native_cs, 0, f->hz, &other) == XIAOTAI_ERR_BUSY);
    CHECK(ops->open(f->controller, XIAOTAI_SPI_CS_EXTERNAL, 0, f->hz, &other) == XIAOTAI_ERR_BUSY);
    CHECK(f->select_external(f->ctx, 1) == XIAOTAI_OK);
    uint32_t start = f->clocked_bytes(f->ctx);
    segments[2].pulse_cs = 0;
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
    segments[1].pulse_cs = 0;
    segments[2].pulse_cs = 1;
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_ERR_NOT_SUPPORTED);
    CHECK(f->clocked_bytes(f->ctx) == start);
    segments[2].pulse_cs = 0;
    CHECK(ops->transfer(bus, segments, 3, 100) == XIAOTAI_OK);
    CHECK(f->clocked_bytes(f->ctx) - start == 3);
    CHECK(f->select_external(f->ctx, 0) == XIAOTAI_OK);
    CHECK(ops->close(bus) == XIAOTAI_OK);
    return 0;
}

int chip_check_stream(const xiaotai_chip_cap_t *cap, uint32_t id,
                      const chip_stream_fixture_t *f, int cancel)
{
    CHECK(chip_check_cap(cap, id, 0) == XIAOTAI_OK);
    CHECK(f && f->returns && f->config.struct_size >= sizeof(f->config));
    const uint32_t mode = f->config.mode;
    CHECK(mode && !(mode & (mode - 1)) && (cap->features & mode));
    CHECK(mode & (capture_modes(id) | submit_modes(id)));
    const xiaotai_stream_ops_t *ops = (const xiaotai_stream_ops_t *)cap->ops;
    xiaotai_stream_t *stream = NULL;
    uint32_t alignment = 0;
    CHECK(ops->open(&f->config, &stream, &alignment) == XIAOTAI_OK && stream);
    CHECK(alignment && !(alignment & (alignment - 1)));
    const uint32_t start = f->returns(f->ctx);
    if (mode & capture_modes(id)) {
        xiaotai_loan_t *loan = NULL;
        const uint8_t *data = NULL;
        xiaotai_buffer_t info = {sizeof(info), 0, 0, 0, 0, 0, 0, 0, 0};
        CHECK(ops->acquire(stream, &loan, &data, &info, 100) == XIAOTAI_OK);
        CHECK(loan && data && !((uintptr_t)data % alignment));
        CHECK(info.bytes && info.bytes <= info.capacity && info.capacity <= cap->limit);
        CHECK(ops->close(stream, 0) == XIAOTAI_ERR_BUSY);
        CHECK(f->returns(f->ctx) == start);
        CHECK(ops->release(loan) == XIAOTAI_OK);
    } else {
        xiaotai_job_t *job = NULL;
        CHECK(f->complete && f->info.struct_size >= sizeof(f->info));
        CHECK(ops->submit(stream, f->input, &f->info, f->reference, f->output,
                          f->capacity, &job) == XIAOTAI_OK && job);
        xiaotai_err_t result = XIAOTAI_FAIL;
        uint32_t bytes = UINT32_MAX;
        CHECK(ops->wait(job, 0, &result, &bytes) == XIAOTAI_ERR_TIMEOUT);
        CHECK(result == XIAOTAI_FAIL && bytes == UINT32_MAX && f->returns(f->ctx) == start);
        CHECK(ops->close(stream, 0) == XIAOTAI_ERR_BUSY && f->returns(f->ctx) == start);
        if (cancel) {
            CHECK(ops->cancel(job, 0) == XIAOTAI_ERR_TIMEOUT && f->returns(f->ctx) == start);
            f->complete(f->ctx);
            CHECK(f->returns(f->ctx) == start);
            CHECK(ops->cancel(job, 100) == XIAOTAI_OK);
        } else {
            f->complete(f->ctx);
            CHECK(f->returns(f->ctx) == start);
            CHECK(ops->wait(job, 100, &result, &bytes) == XIAOTAI_OK);
            CHECK(result == f->expected_result && bytes <= f->capacity);
            CHECK(result == XIAOTAI_OK || bytes == 0);
        }
    }
    CHECK(f->returns(f->ctx) - start == 1);
    CHECK(ops->close(stream, 100) == XIAOTAI_OK);
    CHECK(f->returns(f->ctx) - start == 1);
    return 0;
}
