// SPDX-License-Identifier: MIT
#include "codec_internal.h"
#ifdef BUS_CODEC_JPEG
#include "codec_jpeg_internal.h"
#endif
#ifdef BUS_CODEC_AEC
#include "codec_aec_internal.h"
#endif
#include "xiaotai/port/mem.h"

typedef struct {
#ifdef BUS_CODEC_JPEG
    jpeg_backend_t *jpeg;
    uint32_t width, height;
#endif
#ifdef BUS_CODEC_AEC
    aec_backend_t *aec;
    uint32_t block_bytes;
#endif
    uint32_t produced;
    xiaotai_err_t result;
    bool pending, closing;
} codec_t;

#ifdef BUS_CODEC_JPEG
static bool jpeg_available(void)
{
#ifdef ESP_PLATFORM
    return xiaotai_mem_has_external();
#else
    return true;
#endif
}

static xiaotai_err_t open_jpeg(const xiaotai_stream_config_t *c, uint32_t quality,
                               xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_JPEG_ENCODE || !c->width || c->width % 2 || !c->height ||
        c->rate_hz || c->channels || !quality || quality > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (c->width > CODEC_LIMIT / 2 / c->height) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->format != XIAOTAI_FORMAT_YUYV || c->endpoint || !jpeg_available()) return XIAOTAI_ERR_NOT_SUPPORTED;
    codec_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    xiaotai_err_t err = codec_jpeg_create(c->width, c->height, quality, &e->jpeg);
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
#endif

#ifdef BUS_CODEC_AEC
static xiaotai_err_t open_aec(const xiaotai_stream_config_t *c, const xiaotai_codec_aec_config_t *a,
                              xiaotai_stream_t **out, uint32_t *alignment, uint32_t *samples)
{
    if (!c || !a || !out || !alignment || !samples) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_AEC || c->width || c->height || !c->rate_hz || !c->channels ||
        !a->filter_blocks || a->high_performance > 1 || a->suppression > 2)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->endpoint || c->format != XIAOTAI_FORMAT_S16LE || c->channels != 1 ||
        c->rate_hz != 16000 || a->filter_blocks > 8) return XIAOTAI_ERR_NOT_SUPPORTED;
    codec_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    uint32_t count;
    xiaotai_err_t err = codec_aec_create(a, &e->aec, &count);
    if (err) {
        xiaotai_mem_free(e);
        return err;
    }
    e->block_bytes = 2U * count;
    *samples = count;
    *alignment = AEC_ALIGNMENT;
    *out = (void *)e;
    return XIAOTAI_OK;
}

static bool overlaps(uintptr_t a, uintptr_t b, uint32_t n)
{
    return (a < b ? b - a : a - b) < n;
}
#endif

static xiaotai_err_t open_mode(const xiaotai_stream_config_t *c, xiaotai_stream_t **out,
                               uint32_t *alignment, uint32_t modes)
{
    if (!c || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t valid = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_DECODE |
                           XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_DECODE |
                           XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_DENOISE | XIAOTAI_CODEC_ROTATE90_COVER;
    if (!(c->mode & valid) || (c->mode & (c->mode - 1U))) return XIAOTAI_ERR_INVALID_ARG;
    if (!(c->mode & modes)) return XIAOTAI_ERR_NOT_SUPPORTED;
#ifdef BUS_CODEC_AEC
    if (c->mode == XIAOTAI_CODEC_AEC) {
        const xiaotai_codec_aec_config_t defaults = {sizeof(defaults), 4, 0, 0};
        uint32_t samples;
        return open_aec(c, &defaults, out, alignment, &samples);
    }
#endif
#ifdef BUS_CODEC_JPEG
    if (c->mode == XIAOTAI_CODEC_JPEG_ENCODE) return open_jpeg(c, 75, out, alignment);
#endif
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

#ifdef BUS_CODEC_AEC
static xiaotai_err_t open_audio(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    return open_mode(c, out, alignment, XIAOTAI_CODEC_AEC);
}
#define AEC_BITS (XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG)
#else
#define AEC_BITS 0U
#endif

#ifdef BUS_CODEC_JPEG
static xiaotai_err_t open_default(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    return open_mode(c, out, alignment, XIAOTAI_CODEC_JPEG_ENCODE | AEC_BITS);
}
#endif

static xiaotai_err_t submit(xiaotai_stream_t *stream, const uint8_t *input, const xiaotai_buffer_t *b,
                             const uint8_t *reference, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    codec_t *e = (void *)stream;
    if (!e || !input || !b || !output || !job) return XIAOTAI_ERR_INVALID_ARG;
    if (e->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (e->pending) return XIAOTAI_ERR_BUSY;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
#ifdef BUS_CODEC_AEC
    if (e->aec) {
        const uint32_t n = e->block_bytes;
        uintptr_t m = (uintptr_t)input, r = (uintptr_t)reference, o = (uintptr_t)output;
        if (!reference || b->x || b->y || b->width || b->height || b->stride ||
            (m | r | o) % AEC_ALIGNMENT || overlaps(m, r, n) || overlaps(m, o, n) || overlaps(r, o, n))
            return XIAOTAI_ERR_INVALID_ARG;
        if (b->bytes != n || b->capacity < n || capacity < n ||
            b->capacity > CODEC_LIMIT || capacity > CODEC_LIMIT) return XIAOTAI_ERR_INVALID_SIZE;
        codec_aec_process(e->aec, input, reference, output);
        e->produced = n;
    }
#endif
#ifdef BUS_CODEC_JPEG
    if (e->jpeg) {
        if (reference) return XIAOTAI_ERR_INVALID_ARG;
        if (b->x || b->y || b->width != e->width || b->height != e->height) return XIAOTAI_ERR_INVALID_ARG;
        if (!capacity || capacity > CODEC_LIMIT || b->capacity > CODEC_LIMIT || b->bytes > b->capacity ||
            b->stride < 2 * e->width || b->stride > CODEC_LIMIT / e->height || b->bytes != b->stride * e->height)
            return XIAOTAI_ERR_INVALID_SIZE;
        e->produced = 0;
        e->result = codec_jpeg_process(e->jpeg, input, b->stride, output, capacity, &e->produced);
    }
#endif
    e->pending = true;
    *job = (void *)e;
    return XIAOTAI_OK;
}

static xiaotai_err_t collect(xiaotai_job_t *job, uint32_t timeout_ms, xiaotai_err_t *result, uint32_t *produced)
{
    (void)timeout_ms; /* Processing finished before submit returned. */
    codec_t *e = (void *)job;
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
    codec_t *e = (void *)stream;
    if (!e) return XIAOTAI_ERR_INVALID_ARG;
    e->closing = true;
    if (e->pending) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = XIAOTAI_OK;
#ifdef BUS_CODEC_JPEG
    if (e->jpeg) err = codec_jpeg_destroy(e->jpeg);
#endif
#ifdef BUS_CODEC_AEC
    if (e->aec) err = codec_aec_destroy(e->aec);
#endif
    if (err) return err;
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

#define STREAM_OPS(entry) { .open = entry, .submit = submit, .wait = collect, .cancel = cancel, .close = finish }
#define CODEC_CAP(bits, table) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_CODEC, XIAOTAI_CODEC_API_VERSION_MAJOR, \
    XIAOTAI_CODEC_API_VERSION_MINOR, XIAOTAI_CODEC_API_VERSION_PATCH, bits, CODEC_LIMIT, sizeof(table), &table}

const xiaotai_chip_cap_t *codec_query(void)
{
#ifdef BUS_CODEC_JPEG
    static const xiaotai_codec_aec_ops_t ops = {
        .base = {.stream = STREAM_OPS(open_default), .open_jpeg = open_jpeg},
#ifdef BUS_CODEC_AEC
        .open_aec = open_aec,
#endif
    };
    static const xiaotai_chip_cap_t cap = CODEC_CAP(XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY |
                                                    AEC_BITS, ops);
    if (jpeg_available()) return &cap;
#endif
    /* JPEG requires external memory on device. AEC can use internal RAM. */
#ifdef BUS_CODEC_AEC
    static const xiaotai_codec_aec_ops_t audio = {.base.stream = STREAM_OPS(open_audio), .open_aec = open_aec};
    static const xiaotai_chip_cap_t audio_cap = CODEC_CAP(AEC_BITS, audio);
    return &audio_cap;
#else
    return NULL;
#endif
}
