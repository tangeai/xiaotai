// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/h264_encoder.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <string.h>

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

struct xiaotai_h264_encoder {
    const xiaotai_codec_h264_ops_t *ops;
    xiaotai_stream_t *stream;
    xiaotai_job_t *pending;
    xiaotai_h264_encoder_t *next;
    xiaotai_buffer_t info;
    uint8_t *staging, *output;
    uint32_t rows, capacity, alignment;
    bool recover, borrow;
    xiaotai_h264_stats_t stats;
};

static xiaotai_err_t discover(const xiaotai_codec_h264_ops_t **ops, const xiaotai_chip_cap_t **descriptor)
{
    const xiaotai_chip_cap_t *api = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (api->struct_size < sizeof(*api)) return XIAOTAI_ERR_INVALID_SIZE;
    if (api->id != XIAOTAI_CHIP_DISCOVERY || api->major != XIAOTAI_CHIP_API_VERSION_MAJOR)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bits = XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG;
    if (cap->id != XIAOTAI_CHIP_CODEC || cap->major != XIAOTAI_CODEC_API_VERSION_MAJOR ||
        cap->minor < 4 || !cap->limit || (cap->features & bits) != bits || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**ops)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_codec_h264_ops_t *table = cap->ops;
    const xiaotai_stream_ops_t *io = &table->base.base.stream;
    if (!io->open || !io->submit || !io->wait || !io->cancel || !io->close ||
        !table->open_h264 || !table->submit_h264) return XIAOTAI_ERR_NOT_SUPPORTED;
    *ops = table;
    if (descriptor) *descriptor = cap;
    return XIAOTAI_OK;
}

bool xiaotai_h264_available(void)
{
    const xiaotai_codec_h264_ops_t *ops;
    return discover(&ops, NULL) == XIAOTAI_OK;
}

enum { WAIT_MS = 100 };
static _Atomic(xiaotai_h264_encoder_t *) deferred;

static void reap(xiaotai_h264_encoder_t *e)
{
    const xiaotai_stream_ops_t *io = &e->ops->base.base.stream;
    xiaotai_err_t status;
    uint32_t bytes;
    if (io->cancel(e->pending, WAIT_MS)) {
        if (io->wait(e->pending, WAIT_MS, &status, &bytes)) return;
        /* A completed but discarded frame may now be the encoder's reference. */
        if (!status) e->recover = true;
    }
    e->pending = NULL;
}

/* The outer close consumes the handle. Retain the stream and both loans on
 * any error. Each subsequent open makes one bounded pass over this list. */
xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *e)
{
    if (!e) return XIAOTAI_OK;
    if (e->pending) reap(e);
    if (e->stream) {
        xiaotai_err_t err = e->ops->base.base.stream.close(e->stream, WAIT_MS);
        if (err) {
            e->next = atomic_load(&deferred);
            while (!atomic_compare_exchange_weak(&deferred, &e->next, e)) {}
            return err;
        }
    }
    xiaotai_mem_free(e->staging);
    xiaotai_mem_free(e->output);
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

static xiaotai_err_t retry_deferred(void)
{
    xiaotai_h264_encoder_t *e = atomic_exchange(&deferred, NULL);
    xiaotai_err_t err = XIAOTAI_OK;
    while (e) {
        xiaotai_h264_encoder_t *next = e->next;
        if (xiaotai_h264_finish(e)) err = XIAOTAI_ERR_BUSY;
        e = next;
    }
    return err;
}

static bool reserve_input(xiaotai_h264_encoder_t *e)
{
    size_t align = e->alignment < sizeof(void *) ? sizeof(void *) : e->alignment;
    e->staging = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, align, e->info.bytes);
    return e->staging != NULL;
}

static xiaotai_err_t reserve(xiaotai_h264_encoder_t *e, const xiaotai_h264_config_t *c,
                              uint32_t in, uint32_t out, uint32_t limit)
{
    if (!e->stream || !in || (in & (in - 1)) || !out || (out & (out - 1))) return XIAOTAI_FAIL;
    size_t capacity = c->output_capacity;
    if (!capacity) {
        size_t base = (size_t)c->width * c->rows / 4;
        if (out - 1 > SIZE_MAX - base) return XIAOTAI_ERR_INVALID_SIZE;
        capacity = (base + out - 1) & ~((size_t)out - 1);
    }
    if (!capacity || capacity > limit || capacity % out) return XIAOTAI_ERR_INVALID_SIZE;
    e->capacity = (uint32_t)capacity;
    e->alignment = in;
    if (!e->borrow && !reserve_input(e)) return XIAOTAI_ERR_NO_MEM;
    e->output = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, out < sizeof(void *) ? sizeof(void *) : out, capacity);
    return e->output ? XIAOTAI_OK : XIAOTAI_ERR_NO_MEM;
}

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *c, xiaotai_h264_encoder_t **encoder)
{
    if (!encoder) return XIAOTAI_ERR_INVALID_ARG;
    *encoder = NULL;
    if (retry_deferred()) return XIAOTAI_ERR_BUSY;
    const xiaotai_codec_h264_ops_t *ops;
    const xiaotai_chip_cap_t *cap;
    xiaotai_err_t err = discover(&ops, &cap);
    if (err) return err;
    const uint32_t limit = cap->limit;
    if (!c || !c->width || !c->height || c->width % 2 || c->height % 2 ||
        c->rows < c->height || c->rows % 2) return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t stride = c->width / 2U * 3U;
    if (stride > limit / c->rows || c->output_capacity > limit) return XIAOTAI_ERR_INVALID_SIZE;
    xiaotai_h264_encoder_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->ops = ops;
    e->borrow = cap->minor >= 5 && (cap->features & XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT);
    e->rows = c->rows;
    e->info = (xiaotai_buffer_t){.struct_size = sizeof(e->info), .bytes = stride * c->rows,
        .capacity = stride * c->rows, .stride = stride, .width = c->width, .height = c->height};
    const xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_CODEC_H264_ENCODE,
        .format = XIAOTAI_FORMAT_YUV420_PAIRED, .width = c->width, .height = c->height};
    const xiaotai_codec_h264_config_t options = {sizeof(options), c->rows, c->fps, c->key_interval,
        c->bitrate_bps, c->min_qp, c->max_qp, c->full_range};
    uint32_t in = 0, out = 0;
    err = ops->open_h264(&cfg, &options, &e->stream, &in, &out);
    if (!err) err = reserve(e, c, in, out, limit);
    if (err) return xiaotai_h264_finish(e) ? XIAOTAI_ERR_INVALID_STATE : err;
    *encoder = e;
    return XIAOTAI_OK;
}

static xiaotai_err_t encode(xiaotai_h264_encoder_t *e, const xiaotai_camera_frame_t *f,
                            bool force, xiaotai_h264_packet_t *packet)
{
    if (e->pending) return XIAOTAI_ERR_INVALID_STATE;
    if (!f->data || f->format != XIAOTAI_CAMERA_YUV420_PAIRED || f->width != e->info.width ||
        f->height != e->info.height || f->rows != e->rows || f->size < e->info.bytes)
        return XIAOTAI_ERR_INVALID_SIZE;
    /* The camera contract fixes the packed stride. Extra bytes may be a
     * device tail, never infer a larger stride from them. */
    const uintptr_t src = (uintptr_t)f->data, dst = (uintptr_t)e->output;
    if (src > UINTPTR_MAX - f->size || dst > UINTPTR_MAX - e->capacity)
        return XIAOTAI_ERR_INVALID_SIZE;
    const uint8_t *input = f->data;
    const bool packed = f->size == e->info.bytes;
    if (!e->borrow || !packed || src % e->alignment ||
        (src < dst + e->capacity && dst < src + e->info.bytes)) {
        if (!e->staging && !reserve_input(e)) return XIAOTAI_ERR_NO_MEM;
        memcpy(e->staging, input, e->info.bytes);
        input = e->staging;
    }
    e->info.timestamp_us = f->captured_us > 0 ? (uint64_t)f->captured_us : 0;
    const int64_t start = xiaotai_time_us();
    xiaotai_job_t *job = NULL;
    force = force || e->recover;
    xiaotai_err_t err = e->ops->submit_h264(e->stream, input, &e->info, force, e->output, e->capacity, &job);
    if (err) return err;
    if (!job) return XIAOTAI_FAIL;
    xiaotai_err_t result;
    uint32_t n;
    err = e->ops->base.base.stream.wait(job, WAIT_MS, &result, &n);
    if (err) {
        e->pending = job;
        reap(e);
        return err;
    }
    if (result) return result;
    /* The port advanced its reference chain. Only delivery commits this frame. */
    e->recover = true;
    if (!n || n > e->capacity) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t spent = (uint32_t)(xiaotai_time_us() - start);
    xiaotai_h264_nals_t nals;
    xiaotai_h264_scan(e->output, n, &nals);
    bool key = nals.idr && nals.sps && nals.pps;
    if (!nals.valid || (nals.idr && nals.slices) || (!nals.slices && !key) ||
        ((force || !e->stats.frames) && !key)) return XIAOTAI_FAIL;
    *packet = (xiaotai_h264_packet_t){.data = e->output, .size = n, .key = key, .encode_us = spent, .nals = nals};
    e->recover = false;
    ++e->stats.frames;
    e->stats.keys += key;
    e->stats.raw_bytes += e->info.bytes;
    e->stats.coded_bytes += n;
    e->stats.encode_us += spent;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *e, const xiaotai_camera_frame_t *f,
                                  bool force, xiaotai_h264_packet_t *packet)
{
    if (!packet) return XIAOTAI_ERR_INVALID_ARG;
    *packet = (xiaotai_h264_packet_t){0};
    if (!e || !f) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = encode(e, f, force, packet);
    if (err) ++e->stats.errors;
    return err;
}

void xiaotai_h264_stats(const xiaotai_h264_encoder_t *e, xiaotai_h264_stats_t *stats)
{
    if (stats) *stats = e ? e->stats : (xiaotai_h264_stats_t){0};
}

void xiaotai_h264_close(xiaotai_h264_encoder_t *e)
{
    (void)xiaotai_h264_finish(e);
}
