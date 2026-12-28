// SPDX-License-Identifier: MIT
#include "codec_jpeg_internal.h"
#include "xiaotai/port/mem.h"

#define JPEG_LIMIT (2U * 1024U * 1024U)

typedef struct {
    jpeg_backend_t *backend;
    uint32_t width, height, produced;
    xiaotai_err_t result;
    bool pending, closing;
} encoder_t;

static xiaotai_err_t open_jpeg(const xiaotai_stream_config_t *c, uint32_t quality,
                               xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_JPEG_ENCODE || !c->width || c->width % 2 || !c->height ||
        c->rate_hz || c->channels || !quality || quality > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (c->width > JPEG_LIMIT / 2 / c->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->format != XIAOTAI_FORMAT_YUYV || c->endpoint) return XIAOTAI_ERR_NOT_SUPPORTED;
    encoder_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    xiaotai_err_t err = codec_jpeg_create(c->width, c->height, quality, &e->backend);
    if (err) {
        xiaotai_mem_free(e);
        return err;
    }
    e->width = c->width;
    e->height = c->height;
    *alignment = 1;
    *out = (void *)e;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_default(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    return open_jpeg(c, 75, out, alignment);
}

static xiaotai_err_t submit(xiaotai_stream_t *stream, const uint8_t *input, const xiaotai_buffer_t *b,
                             const uint8_t *reference, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    encoder_t *e = (void *)stream;
    if (!e || !input || !b || reference || !output || !job) return XIAOTAI_ERR_INVALID_ARG;
    if (e->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (e->pending) return XIAOTAI_ERR_BUSY;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
    if (b->x || b->y || b->width != e->width || b->height != e->height) return XIAOTAI_ERR_INVALID_ARG;
    if (!capacity || capacity > JPEG_LIMIT || b->capacity > JPEG_LIMIT || b->bytes > b->capacity ||
        b->stride < 2 * e->width || b->stride > JPEG_LIMIT / e->height || b->bytes != b->stride * e->height)
        return XIAOTAI_ERR_INVALID_SIZE;
    e->produced = 0;
    e->result = codec_jpeg_process(e->backend, input, b->stride, output, capacity, &e->produced);
    e->pending = true;
    *job = (void *)e;
    return XIAOTAI_OK;
}

static xiaotai_err_t collect(xiaotai_job_t *job, uint32_t timeout_ms, xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms; /* Processing finished before submit returned. */
    encoder_t *e = (void *)job;
    if (!e || !result || !produced) return XIAOTAI_ERR_INVALID_ARG;
    if (!e->pending) return XIAOTAI_ERR_INVALID_STATE;
    *result = e->result;
    *produced = e->result ? 0 : e->produced;
    e->pending = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t cancel(xiaotai_job_t *job, uint32_t timeout_ms)
{
    xiaotai_err_t result;
    uint32_t produced;
    return collect(job, timeout_ms, &result, &produced);
}

static xiaotai_err_t finish(xiaotai_stream_t *stream, uint32_t timeout_ms)
{
    (void)timeout_ms;
    encoder_t *e = (void *)stream;
    if (!e) return XIAOTAI_ERR_INVALID_ARG;
    e->closing = true;
    if (e->pending) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = codec_jpeg_destroy(e->backend);
    if (err) return err;
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

const xiaotai_chip_cap_t *codec_jpeg_query(void)
{
    static const xiaotai_codec_jpeg_ops_t ops = {
        .stream = {.open = open_default, .submit = submit, .wait = collect, .cancel = cancel, .close = finish},
        .open_jpeg = open_jpeg,
    };
    static const xiaotai_chip_cap_t cap = {
        sizeof(cap), XIAOTAI_CHIP_CODEC, XIAOTAI_CODEC_API_VERSION_MAJOR, XIAOTAI_CODEC_API_VERSION_MINOR,
        XIAOTAI_CODEC_API_VERSION_PATCH, XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY,
        JPEG_LIMIT, sizeof(ops), &ops,
    };
#ifdef ESP_PLATFORM
    if (!xiaotai_mem_has_external()) return NULL;
#endif
    return &cap;
}
