// SPDX-License-Identifier: MIT
#include "h264_device.h"
#include "cache_internal.h"

enum { INPUT_ALIGNMENT = 16, OUTPUT_ALIGNMENT = 128 };

struct h264_backend {
    h264_device_t device;
    const xiaotai_cache_ops_t *cache;
    bool running;
};

static const xiaotai_cache_ops_t *encoder_cache(void)
{
    const xiaotai_chip_cap_t *cap = bus_cache_query();
    const uint32_t bits = XIAOTAI_CACHE_BULK | XIAOTAI_CACHE_PARTIAL_CLEAN;
    if (!xiaotai_mem_has_external() || !cap || cap->struct_size < sizeof(*cap) ||
        cap->id != XIAOTAI_CHIP_CACHE || cap->major != XIAOTAI_CACHE_API_VERSION_MAJOR ||
        (cap->features & bits) != bits || !cap->limit || OUTPUT_ALIGNMENT % cap->limit ||
        cap->ops_size < sizeof(xiaotai_cache_ops_t) || !cap->ops) return NULL;
    const xiaotai_cache_ops_t *ops = cap->ops;
    return ops->clean && ops->invalidate ? ops : NULL;
}

bool codec_h264_available(void) { return encoder_cache() != NULL; }

xiaotai_err_t codec_h264_destroy(h264_backend_t *e)
{
    if (e->running) {
        xiaotai_err_t err = idf_h264_device.stop(&e->device);
        if (err) return err;
        e->running = false;
    }
    if (e->device.encoder) {
        xiaotai_err_t err = idf_h264_device.release(&e->device);
        if (err) return err;
    }
    *e = (h264_backend_t){0};
    return XIAOTAI_OK;
}

xiaotai_err_t codec_h264_create(const xiaotai_stream_config_t *c, const xiaotai_codec_h264_config_t *a,
                                h264_backend_t **out, uint32_t *input_alignment, uint32_t *output_alignment)
{
    /* The stream reservation serializes access to the single hardware slot.
     * A failed rollback remains here for the next open to retry. */
    static h264_backend_t slot;
    if (slot.device.encoder && codec_h264_destroy(&slot)) return XIAOTAI_ERR_BUSY;
    if (c->width < 80 || c->width > 1920 || c->width % 16 || c->height < 80 || c->height > 2032 ||
        a->rows != ((c->height + 15U) & ~15U) || a->fps > UINT8_MAX || a->key_interval > UINT8_MAX)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    slot.cache = encoder_cache();
    if (!slot.cache) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err = idf_h264_device.prepare(&slot.device, c, a);
    if (err || !slot.device.encoder || !slot.device.control) {
        if (codec_h264_destroy(&slot)) return XIAOTAI_ERR_INVALID_STATE;
        return err ? err : XIAOTAI_FAIL;
    }
    slot.running = true;
    *input_alignment = INPUT_ALIGNMENT;
    *output_alignment = OUTPUT_ALIGNMENT;
    *out = &slot;
    return XIAOTAI_OK;
}

xiaotai_err_t codec_h264_process(h264_backend_t *e, const uint8_t *input, const xiaotai_buffer_t *b,
                                 bool idr, uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    if (!xiaotai_mem_is_external(output) || !xiaotai_mem_is_external(output + capacity - 1))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_err_t err = e->cache->clean(input, b->bytes);
    if (err) return err;
    /* Write back dirty data from the previous owner before DMA writes the bitstream. */
    err = e->cache->clean(output, capacity);
    if (err) return err;
    err = idf_h264_device.encode(&e->device, input, b, idr, output, capacity, produced);
    if (err) return err;
    if (!*produced || *produced > capacity) return XIAOTAI_ERR_INVALID_SIZE;
    /* Capacity and address are both aligned, so the last cache line belongs to this buffer. */
    return e->cache->invalidate(output, (*produced + OUTPUT_ALIGNMENT - 1U) & ~(OUTPUT_ALIGNMENT - 1U));
}
