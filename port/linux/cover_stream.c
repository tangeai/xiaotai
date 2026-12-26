// SPDX-License-Identifier: MIT
/* One hardware context per open. Execution is synchronous. The stream job
 * keeps the buffers borrowed until wait/cancel, including device errors. */
#include "stream_private.h"
#include "scaler_driver.h"
#include <errno.h>
#include <stdlib.h>

enum { INPUT_WIDTH = 320, INPUT_HEIGHT = 240, PIXEL_BYTES = 4 };
typedef struct {
    xiaotai_stream_t stream;
    xt_scaler_t *device;
    uint32_t size;
} CoverStream;

static xiaotai_err_t device_status(int rc)
{
    switch (rc) {
    case 0: return XIAOTAI_OK;
    case -ENOSYS: case -ENOTSUP: case -ENODEV: return XIAOTAI_ERR_NOT_SUPPORTED;
    case -ENOMEM: return XIAOTAI_ERR_NO_MEM;
    case -EBUSY: case -EAGAIN: return XIAOTAI_ERR_BUSY;
    case -ETIMEDOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t cover_open(const xiaotai_stream_config_t *cfg,
                                xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!cfg || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->struct_size < sizeof(*cfg)) return XIAOTAI_ERR_INVALID_SIZE;
    if (cfg->endpoint || cfg->mode != XIAOTAI_CODEC_ROTATE90_COVER ||
        cfg->format != XIAOTAI_FORMAT_XRGB8888) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cfg->channels || cfg->rate_hz || !cfg->width || !cfg->height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (cfg->width > 4096 || cfg->height > 4096 ||
        INPUT_HEIGHT * cfg->height / cfg->width == 0 ||
        INPUT_HEIGHT * cfg->height > INPUT_WIDTH * cfg->width)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    CoverStream *c = calloc(1, sizeof(*c));
    if (!c) return XIAOTAI_ERR_NO_MEM;
    int rc = xt_port_scaler_open(&c->device, cfg->width, cfg->height);
    if (rc || !c->device) {
        free(c);
        return rc ? device_status(rc) : XIAOTAI_ERR_INVALID_RESPONSE;
    }
    c->size = cfg->width * cfg->height * PIXEL_BYTES;
    return xt_start(&c->stream, cfg, out, alignment, PIXEL_BYTES);
}

static xiaotai_err_t cover_submit(xiaotai_stream_t *stream, const uint8_t *input,
    const xiaotai_buffer_t *info, const uint8_t *reference, uint8_t *output,
    uint32_t capacity, xiaotai_job_t **job)
{
    if (!stream || !info || !input || reference || !output || !job)
        return XIAOTAI_ERR_INVALID_ARG;
    if (stream->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (stream->job.live) return XIAOTAI_ERR_BUSY;
    if (info->struct_size < sizeof(*info)) return XIAOTAI_ERR_INVALID_SIZE;
    if (info->x || info->y || ((uintptr_t)input | (uintptr_t)output) % PIXEL_BYTES)
        return XIAOTAI_ERR_INVALID_ARG;
    if (info->width != INPUT_WIDTH || info->height != INPUT_HEIGHT ||
        info->stride != INPUT_WIDTH * PIXEL_BYTES) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (info->bytes != info->stride * info->height || info->capacity < info->bytes ||
        info->capacity > XT_COVER_LIMIT || capacity > XT_COVER_LIMIT)
        return XIAOTAI_ERR_INVALID_SIZE;
    CoverStream *c = (CoverStream *)stream;
    if (capacity < c->size) return xt_complete(stream, job, XIAOTAI_ERR_INVALID_SIZE);
    uintptr_t src = (uintptr_t)input, dst = (uintptr_t)output;
    if ((src <= dst && dst - src < info->bytes) || (dst < src && src - dst < c->size))
        return XIAOTAI_ERR_INVALID_ARG;
    int rc = xt_port_scaler_fit(c->device, (const uint32_t *)input, info->bytes,
                                output, c->size);
    xt_complete(stream, job, device_status(rc));
    if (!rc) stream->job.produced = c->size;
    return XIAOTAI_OK;
}

static xiaotai_err_t cover_close(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (!stream) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t rc = xt_stop(stream);
    if (rc) return rc;
    CoverStream *c = (CoverStream *)stream;
    xt_port_scaler_close(c->device);
    free(c);
    return XIAOTAI_OK;
}

const xiaotai_codec_ops_t xt_linux_cover_ops = {
    .open = cover_open, .submit = cover_submit, .wait = xt_wait,
    .cancel = xt_cancel, .close = cover_close,
};
