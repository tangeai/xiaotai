// SPDX-License-Identifier: MIT
/* Packed camera frames use the chip codec. Keep the legacy packet lifetime
 * here, above the driver layer, by owning the output until the next encode. */
#include "xiaotai/drivers/jpeg_encoder.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/codec.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include <string.h>

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

struct xiaotai_jpeg_encoder {
    const xiaotai_stream_ops_t *ops;
    xiaotai_stream_t *stream;
    xiaotai_job_t *pending;
    xiaotai_jpeg_encoder_t *next;
    xiaotai_buffer_t info;
    uint8_t *output, *staging;
    uint32_t capacity, alignment;
    bool borrow;
};

static xiaotai_err_t discover(const xiaotai_codec_jpeg_ops_t **ops, const xiaotai_chip_cap_t **descriptor)
{
    const xiaotai_chip_cap_t *api = xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api || api->struct_size < sizeof(*api) || api->id != XIAOTAI_CHIP_DISCOVERY ||
        api->major != XIAOTAI_CHIP_API_VERSION_MAJOR) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bits = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY;
    if (cap->id != XIAOTAI_CHIP_CODEC || cap->major != XIAOTAI_CODEC_API_VERSION_MAJOR || cap->minor < 2 ||
        !cap->limit || (cap->features & bits) != bits || !cap->ops) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**ops)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_codec_jpeg_ops_t *table = cap->ops;
    const xiaotai_stream_ops_t *s = &table->stream;
    if (!s->open || !s->submit || !s->wait || !s->cancel || !s->close || !table->open_jpeg)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    *ops = table;
    if (descriptor) *descriptor = cap;
    return XIAOTAI_OK;
}

bool xiaotai_jpeg_available(void)
{
    const xiaotai_codec_jpeg_ops_t *ops;
    return discover(&ops, NULL) == XIAOTAI_OK;
}

/* HAL close consumes the public handle even on error. Keep failed streams
 * and their buffers reachable for another cleanup pass before reopening. */
static _Atomic(xiaotai_jpeg_encoder_t *) deferred;
enum { JPEG_WAIT_MS = 100 };

static void retire_job(xiaotai_jpeg_encoder_t *e)
{
    xiaotai_err_t result;
    uint32_t n;
    if (!e->ops->cancel(e->pending, JPEG_WAIT_MS) ||
        !e->ops->wait(e->pending, JPEG_WAIT_MS, &result, &n))
        e->pending = NULL;
}

xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *e)
{
    if (!e) return XIAOTAI_OK;
    if (e->stream) {
        if (e->pending) retire_job(e);
        xiaotai_err_t err = e->ops->close(e->stream, JPEG_WAIT_MS);
        if (err) {
            e->next = atomic_load(&deferred);
            while (!atomic_compare_exchange_weak(&deferred, &e->next, e)) {
            }
            return err;
        }
    }
    xiaotai_mem_free(e->output);
    xiaotai_mem_free(e->staging);
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

static xiaotai_err_t retry_deferred(void)
{
    xiaotai_jpeg_encoder_t *e = atomic_exchange(&deferred, NULL);
    xiaotai_err_t err = XIAOTAI_OK;
    while (e) {
        xiaotai_jpeg_encoder_t *next = e->next;
        if (xiaotai_jpeg_finish(e)) err = XIAOTAI_ERR_BUSY;
        e = next;
    }
    return err;
}

static bool reserve_input(xiaotai_jpeg_encoder_t *e)
{
    size_t align = e->alignment < sizeof(void *) ? sizeof(void *) : e->alignment;
    e->staging = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, align, e->info.bytes);
    return e->staging != NULL;
}

xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *c, size_t capacity,
                                         xiaotai_jpeg_encoder_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (retry_deferred()) return XIAOTAI_ERR_BUSY;
    const xiaotai_codec_jpeg_ops_t *ops;
    const xiaotai_chip_cap_t *cap;
    xiaotai_err_t err = discover(&ops, &cap);
    if (err) return err;
    const uint32_t limit = cap->limit;
    if (!c || !c->width || !c->height || c->width % 2 || !c->quality || c->quality > 100)
        return XIAOTAI_ERR_INVALID_ARG;
    if (c->width > limit / 2 / c->height || capacity > limit) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bytes = 2U * c->width * c->height;
    xiaotai_jpeg_encoder_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->ops = &ops->stream;
    e->borrow = cap->minor >= 5 && (cap->features & XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT);
    e->capacity = capacity ? (uint32_t)capacity : bytes / 2;
    e->info = (xiaotai_buffer_t){.struct_size = sizeof(e->info), .bytes = bytes, .capacity = bytes,
                                 .stride = 2U * c->width, .width = c->width, .height = c->height};
    const xiaotai_stream_config_t cfg = {.struct_size = sizeof(cfg), .mode = XIAOTAI_CODEC_JPEG_ENCODE,
                                         .format = XIAOTAI_FORMAT_YUYV, .width = c->width, .height = c->height};
    err = ops->open_jpeg(&cfg, c->quality, &e->stream, &e->alignment);
    if (!err && (!e->stream || !e->alignment || (e->alignment & (e->alignment - 1)))) err = XIAOTAI_FAIL;
    if (!err) {
        size_t align = e->alignment < sizeof(void *) ? sizeof(void *) : e->alignment;
        e->output = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, align, e->capacity);
        if (!e->output || (!e->borrow && !reserve_input(e))) err = XIAOTAI_ERR_NO_MEM;
    }
    if (err) return xiaotai_jpeg_finish(e) ? XIAOTAI_ERR_INVALID_STATE : err;
    *out = e;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *e, const xiaotai_camera_frame_t *f,
                                  xiaotai_jpeg_packet_t *packet)
{
    if (!e || !f || !packet || !f->data) return XIAOTAI_ERR_INVALID_ARG;
    *packet = (xiaotai_jpeg_packet_t){0};
    if (f->format != XIAOTAI_CAMERA_YUV422 || f->width != e->info.width || f->height != e->info.height ||
        f->size < e->info.bytes) return XIAOTAI_ERR_INVALID_ARG;
    if (e->pending) return XIAOTAI_ERR_INVALID_STATE;
    /* The camera contract fixes the packed stride. Extra bytes may be a
     * device tail, never infer a larger stride from them. */
    const uintptr_t src = (uintptr_t)f->data, dst = (uintptr_t)e->output;
    if (src > UINTPTR_MAX - f->size || dst > UINTPTR_MAX - e->capacity)
        return XIAOTAI_ERR_INVALID_SIZE;
    const uint8_t *input = f->data;
    const bool packed = f->rows == e->info.height && f->size == e->info.bytes;
    if (!e->borrow || !packed || src % e->alignment ||
        (src < dst + e->capacity && dst < src + e->info.bytes)) {
        if (!e->staging && !reserve_input(e)) return XIAOTAI_ERR_NO_MEM;
        memcpy(e->staging, input, e->info.bytes);
        input = e->staging;
    }
    const int64_t start = xiaotai_time_us();
    e->info.timestamp_us = f->captured_us > 0 ? f->captured_us : start;
    xiaotai_job_t *job = NULL;
    xiaotai_err_t err = e->ops->submit(e->stream, input, &e->info, NULL, e->output, e->capacity, &job);
    if (err) return err;
    if (!job) return XIAOTAI_FAIL;
    xiaotai_err_t result;
    uint32_t n;
    err = e->ops->wait(job, JPEG_WAIT_MS, &result, &n);
    if (err) {
        e->pending = job;
        retire_job(e);
        return err;
    }
    if (result) return result;
    if (!n || n > e->capacity) return XIAOTAI_FAIL;
    *packet = (xiaotai_jpeg_packet_t){e->output, n, (uint32_t)(xiaotai_time_us() - start)};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_open(const xiaotai_jpeg_config_t *c, xiaotai_jpeg_encoder_t **out)
{
    return xiaotai_jpeg_open_reserved(c, 0, out);
}

void xiaotai_jpeg_close(xiaotai_jpeg_encoder_t *e)
{
    (void)xiaotai_jpeg_finish(e);
}
