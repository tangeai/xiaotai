// SPDX-License-Identifier: MIT
/* Beken BK7258 L5 AEC backend bridging hal/src/audio_aec.c (xt_aec_*) into L7
 * XIAOTAI_CHIP_CODEC (XIAOTAI_CODEC_AEC). Strictly pure C11 over L7 public
 * port headers and beken_hooks.h; zero vendor SDK or RTOS headers. */
#include "aec_internal.h"
#include "beken_hooks.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/mem.h"

struct xt_aec_device {
    const xiaotai_stream_ops_t *codec;
    xiaotai_stream_t *stream;
};

xiaotai_err_t xt_aec_create(xt_aec_device_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;

    const xiaotai_chip_cap_t *cap = xiaotai_beken_chip_query(XIAOTAI_CHIP_CODEC);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_CODEC ||
        cap->major != 1U || (cap->features & XIAOTAI_CODEC_AEC) == 0U ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_stream_ops_t)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    const xiaotai_stream_ops_t *codec = (const xiaotai_stream_ops_t *)cap->ops;
    if (!codec->open || !codec->submit || !codec->wait || !codec->close) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    xt_aec_device_t *device = (xt_aec_device_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1U, sizeof(*device));
    if (!device) return XIAOTAI_ERR_NO_MEM;

    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg),
        .endpoint = 0U,
        .mode = XIAOTAI_CODEC_AEC,
        .format = XIAOTAI_FORMAT_S16LE,
        .rate_hz = XT_AEC_RATE,
        .channels = 1U,
    };
    uint32_t alignment = 0U;
    xiaotai_stream_t *stream = NULL;
    const xiaotai_err_t err = codec->open(&cfg, &stream, &alignment);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(device);
        return err;
    }

    device->codec = codec;
    device->stream = stream;
    *out = device;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *mic, const int16_t *ref, int16_t *clean)
{
    if (!device || !device->codec || !device->stream || !mic || !ref || !clean) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint32_t bytes = (uint32_t)(XT_AEC_SAMPLES * sizeof(int16_t));
    const xiaotai_buffer_t info = {
        .struct_size = sizeof(info),
        .capacity = bytes,
        .bytes = bytes,
    };
    xiaotai_job_t *job = NULL;
    xiaotai_err_t err = device->codec->submit(device->stream, (const uint8_t *)mic, &info,
                                              (const uint8_t *)ref, (uint8_t *)clean, bytes, &job);
    if (err != XIAOTAI_OK) return err;

    xiaotai_err_t result = XIAOTAI_OK;
    uint32_t produced = 0U;
    err = device->codec->wait(job, 1000U, &result, &produced);
    if (err != XIAOTAI_OK) return err;
    if (result != XIAOTAI_OK) return result;
    return produced == bytes ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_SIZE;
}

xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device)
{
    if (!device) return XIAOTAI_OK;
    xiaotai_err_t err = XIAOTAI_OK;
    if (device->codec && device->stream) {
        err = device->codec->close(device->stream, 1000U);
    }
    xiaotai_mem_free(device);
    return err;
}
