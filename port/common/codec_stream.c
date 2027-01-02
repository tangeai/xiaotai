// SPDX-License-Identifier: MIT
#include "codec_internal.h"
#ifdef BUS_CODEC_JPEG
#include "codec_jpeg_internal.h"
#endif
#ifdef BUS_CODEC_AEC
#include "codec_aec_internal.h"
#endif
#ifdef BUS_CODEC_H264
#include "codec_h264_internal.h"
#include "xiaotai/port/atomic.h"
#endif
#include "xiaotai/port/mem.h"

typedef struct {
#ifdef BUS_CODEC_JPEG
    jpeg_backend_t *jpeg;
#endif
#if defined(BUS_CODEC_JPEG) || defined(BUS_CODEC_H264)
    uint32_t width, height;
#endif
#ifdef BUS_CODEC_H264
    h264_backend_t *h264;
    uint32_t input_alignment, output_alignment, bytes, interval, remaining;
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
    *alignment = codec_jpeg_alignment();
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

#ifdef BUS_CODEC_H264
/* Single encoder reservation. Never publish partially initialized streams. */
static atomic_flag reserved = ATOMIC_FLAG_INIT;

static xiaotai_err_t open_h264(const xiaotai_stream_config_t *c, const xiaotai_codec_h264_config_t *a,
                               xiaotai_stream_t **out, uint32_t *input_alignment, uint32_t *output_alignment)
{
    if (!c || !a || !out || !input_alignment || !output_alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CODEC_H264_ENCODE || c->rate_hz || c->channels || !c->width || !c->height ||
        c->width % 2 || c->height % 2 || a->rows < c->height || a->rows % 2 || !a->fps ||
        !a->key_interval || !a->bitrate_bps || a->min_qp > a->max_qp || a->max_qp > 51 || a->full_range > 1)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->width / 2 > H264_LIMIT / 3 / a->rows) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint || c->format != XIAOTAI_FORMAT_YUV420_PAIRED || a->full_range || !codec_h264_available())
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (atomic_flag_test_and_set(&reserved)) return XIAOTAI_ERR_BUSY;
    codec_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) {
        atomic_flag_clear(&reserved);
        return XIAOTAI_ERR_NO_MEM;
    }
    xiaotai_err_t err = codec_h264_create(c, a, &e->h264, &e->input_alignment, &e->output_alignment);
    if (err || !e->h264) {
        xiaotai_mem_free(e);
        atomic_flag_clear(&reserved);
        return err ? err : XIAOTAI_FAIL;
    }
    e->width = c->width;
    e->height = c->height;
    e->bytes = c->width / 2 * 3 * a->rows;
    e->interval = a->key_interval;
    *input_alignment = e->input_alignment;
    *output_alignment = e->output_alignment;
    *out = (void *)e;
    return XIAOTAI_OK;
}

/* Check the actual access unit, including parameter order, before accepting
 * a new reference picture. Both three- and four-byte start codes are legal. */
static bool valid_unit(const uint8_t *data, uint32_t n, bool idr)
{
    bool sps = false, pps = false, slice = false;
    uint32_t payload = 0;
    for (uint32_t i = 0; i + 3 <= n; ++i) {
        if (data[i] || data[i + 1] || data[i + 2] != 1) continue;
        uint32_t start = i && !data[i - 1] ? i - 1 : i;
        if (payload ? start <= payload : start != 0) return false;
        payload = i + 3;
        if (payload >= n || (data[payload] & 0x80)) return false;
        switch (data[payload] & 31) {
        case 7: sps = true; break;
        case 8: pps = sps; break;
        case 5:
            if (!idr || !pps) return false;
            slice = true;
            break;
        case 1:
            if (idr) return false;
            slice = true;
            break;
        }
        i = payload - 1;
    }
    return slice;
}

static xiaotai_err_t submit_h264(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *b,
                                 uint32_t force, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    codec_t *e = (void *)s;
    if (!e || !input || !b || !output || !job || force > 1) return XIAOTAI_ERR_INVALID_ARG;
    if (!e->h264 || e->closing) return XIAOTAI_ERR_INVALID_STATE;
    if (e->pending) return XIAOTAI_ERR_BUSY;
    uintptr_t src = (uintptr_t)input, dst = (uintptr_t)output;
    if (b->struct_size < sizeof(*b) || b->bytes != e->bytes || b->capacity < b->bytes ||
        b->capacity > H264_LIMIT || !capacity || capacity > H264_LIMIT || capacity % e->output_alignment ||
        src > UINTPTR_MAX - b->capacity || dst > UINTPTR_MAX - capacity) return XIAOTAI_ERR_INVALID_SIZE;
    if (b->x || b->y || b->width != e->width || b->height != e->height || b->stride != e->width / 2 * 3 ||
        src % e->input_alignment || dst % e->output_alignment ||
        (src < dst + capacity && dst < src + b->capacity)) return XIAOTAI_ERR_INVALID_ARG;

    const bool idr = force || !e->remaining;
    e->produced = 0;
    e->result = codec_h264_process(e->h264, input, b, idr, output, capacity, &e->produced);
    if (!e->result && e->produced > capacity) e->result = XIAOTAI_ERR_INVALID_SIZE;
    if (!e->result && !valid_unit(output, e->produced, idr)) e->result = XIAOTAI_FAIL;
    e->remaining = e->result ? 0 : (idr ? e->interval : e->remaining) - 1;
    e->pending = true;
    *job = (void *)e;
    return XIAOTAI_OK;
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

#if defined(BUS_CODEC_AEC) || defined(BUS_CODEC_H264)
static xiaotai_err_t open_audio(const xiaotai_stream_config_t *c, xiaotai_stream_t **out, uint32_t *alignment)
{
    return open_mode(c, out, alignment, XIAOTAI_CODEC_AEC);
}
#endif
#ifdef BUS_CODEC_AEC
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
#ifdef BUS_CODEC_H264
    if (e->h264) {
        if (reference) return XIAOTAI_ERR_INVALID_ARG;
        return submit_h264(stream, input, b, 0, output, capacity, job);
    }
#endif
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
    xiaotai_err_t err = collect(job, timeout_ms, &result, &produced);
#ifdef BUS_CODEC_H264
    codec_t *e = (void *)job;
    if (!err && e->h264) e->remaining = 0;
#endif
    return err;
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
#ifdef BUS_CODEC_H264
    if (e->h264) {
        err = codec_h264_destroy(e->h264);
        if (!err) atomic_flag_clear(&reserved);
    }
#endif
    if (err) return err;
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

#define STREAM_OPS(entry) { .open = entry, .submit = submit, .wait = collect, .cancel = cancel, .close = finish }
#define CODEC_CAP(bits, limit, table) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_CODEC, XIAOTAI_CODEC_API_VERSION_MAJOR, \
    XIAOTAI_CODEC_API_VERSION_MINOR, XIAOTAI_CODEC_API_VERSION_PATCH, bits, limit, sizeof(table), &table}

#ifdef BUS_CODEC_AEC
#define AUDIO_OPEN open_aec
#else
#define AUDIO_OPEN NULL
#endif
/* Only the ESP-IDF software backend binds BUS_CODEC_JPEG to full-frame
 * jpeg_enc_process with task_enable=false. Host and other ports opt out. */
#if defined(ESP_PLATFORM) && defined(BUS_CODEC_JPEG)
#define JPEG_INPUT_DONE XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT
#else
#define JPEG_INPUT_DONE 0U
#endif
#define JPEG_BITS (XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY | JPEG_INPUT_DONE)
#define H264_BITS (XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG)
#define H264_OPS(entry, jpeg) { .base = {.base = {.stream = STREAM_OPS(entry), .open_jpeg = jpeg}, \
    .open_aec = AUDIO_OPEN}, .open_h264 = open_h264, .submit_h264 = submit_h264 }

const xiaotai_chip_cap_t *codec_query(void)
{
    /* Published descriptors are immutable, even when memory/cache availability changes. */
#ifdef BUS_CODEC_H264
    if (codec_h264_available()) {
#ifdef BUS_CODEC_JPEG
        static const xiaotai_codec_h264_ops_t all = H264_OPS(open_default, open_jpeg);
        static const xiaotai_chip_cap_t full = CODEC_CAP(H264_BITS | JPEG_BITS | AEC_BITS, H264_LIMIT, all);
        if (jpeg_available()) return &full;
#endif
        static const xiaotai_codec_h264_ops_t video = H264_OPS(open_audio, NULL);
        static const xiaotai_chip_cap_t cap = CODEC_CAP(H264_BITS | AEC_BITS, H264_LIMIT, video);
        return &cap;
    }
#endif
#ifdef BUS_CODEC_JPEG
    static const xiaotai_codec_aec_ops_t ops = {
        .base = {.stream = STREAM_OPS(open_default), .open_jpeg = open_jpeg}, .open_aec = AUDIO_OPEN,
    };
    static const xiaotai_chip_cap_t cap = CODEC_CAP(JPEG_BITS | AEC_BITS, CODEC_LIMIT, ops);
    if (jpeg_available()) return &cap;
#endif
#ifdef BUS_CODEC_AEC
    static const xiaotai_codec_aec_ops_t audio = {.base.stream = STREAM_OPS(open_audio), .open_aec = open_aec};
    static const xiaotai_chip_cap_t audio_cap = CODEC_CAP(AEC_BITS, CODEC_LIMIT, audio);
    return &audio_cap;
#else
    return NULL;
#endif
}
