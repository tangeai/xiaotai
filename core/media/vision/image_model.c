// SPDX-License-Identifier: MIT
/* Generic RGB image execution. The selected analyzer defines the input
 * dimensions, layout expectations and interpretation of the output grids. */
#include "xiaotai/media_analysis.h"
#include "xiaotai/hal_tensor.h"
#include "xiaotai/port/mem.h"
#include <math.h>
#include <string.h>

struct xiaotai_media_image_model {
    xiaotai_hal_tensor_t *handle;
    xiaotai_hal_tensor_input_t input;
    unsigned count;
    bool closing;
    xiaotai_hal_tensor_format_t outputs[];
};

xiaotai_media_status_t xiaotai_media_image_model_close(xiaotai_media_image_model_t **out)
{
    if (!out) return XIAOTAI_MEDIA_INVALID;
    if (!*out) return XIAOTAI_MEDIA_OK;
    xiaotai_media_image_model_t *m = *out;
    m->closing = true;
    /* A null public handle can still represent an internal HAL rollback.
     * Never issue a second open just to find out whether close succeeded. */
    xiaotai_err_t rc = m->handle ? xiaotai_hal_tensor_close(m->handle) : xiaotai_hal_tensor_reclaim();
    if (rc) return XIAOTAI_MEDIA_IO;
    xiaotai_mem_free(m);
    *out = NULL;
    return XIAOTAI_MEDIA_OK;
}

static bool layout(xiaotai_media_image_model_t *m, unsigned width, unsigned height,
                   xiaotai_media_image_grid_t *grids)
{
    const xiaotai_hal_tensor_format_t *in = &m->input.format;
    if (!m->handle || !m->input.data || in->signed_bytes || in->scale != 0 || in->zero_point ||
        in->shape[0] != 1 ||
        in->shape[1] != height || in->shape[2] != width || in->shape[3] != 3 ||
        width > in->row_bytes / 3U || height > in->bytes / in->row_bytes ||
        in->bytes != height * in->row_bytes) return false;
    for (unsigned i = 0; i < m->count; ++i) {
        const xiaotai_hal_tensor_format_t *f = &m->outputs[i];
        if (!f->signed_bytes || f->shape[0] != 1 || !f->shape[1] || !f->shape[2] || !f->shape[3] ||
            f->shape[2] > f->row_bytes / f->shape[3] || f->shape[1] > f->bytes / f->row_bytes ||
            !isfinite(f->scale) || f->scale <= 0 || f->zero_point < INT8_MIN || f->zero_point > INT8_MAX)
            return false;
        grids[i] = (xiaotai_media_image_grid_t){
            .width = f->shape[2], .height = f->shape[1], .channels = f->shape[3],
            .row_bytes = f->row_bytes, .bytes = f->bytes, .scale = f->scale, .zero_point = f->zero_point};
    }
    return true;
}

xiaotai_media_status_t xiaotai_media_image_model_open(
    xiaotai_media_image_model_t **out, unsigned slot, unsigned width, unsigned height,
    xiaotai_media_image_grid_t *grids, unsigned count)
{
    if (!out || *out || !width || !height || width > UINT32_MAX / height / 3U || !grids || !count ||
        count > (UINT32_MAX - sizeof(xiaotai_media_image_model_t)) / sizeof(xiaotai_hal_tensor_format_t))
        return XIAOTAI_MEDIA_INVALID;
    xiaotai_media_image_model_t *m = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1,
        sizeof(*m) + count * sizeof(*m->outputs));
    if (!m) return XIAOTAI_MEDIA_NO_MEMORY;
    m->count = count;
    *out = m;
    xiaotai_err_t rc = xiaotai_hal_tensor_open(slot, &m->handle, &m->input, m->outputs, count);
    if (!rc && layout(m, width, height, grids)) return XIAOTAI_MEDIA_OK;
    m->closing = true;
    if (!rc || rc == XIAOTAI_ERR_INVALID_ARG || rc == XIAOTAI_ERR_INVALID_SIZE ||
        rc == XIAOTAI_ERR_INVALID_RESPONSE) return XIAOTAI_MEDIA_INVALID;
    if (rc == XIAOTAI_ERR_NO_MEM) return XIAOTAI_MEDIA_NO_MEMORY;
    if (rc == XIAOTAI_ERR_BUSY) return XIAOTAI_MEDIA_BUSY;
    return rc == XIAOTAI_ERR_NOT_SUPPORTED ? XIAOTAI_MEDIA_UNSUPPORTED : XIAOTAI_MEDIA_IO;
}

xiaotai_media_status_t xiaotai_media_image_model_run(
    xiaotai_media_image_model_t *m, const uint8_t *rgb, size_t bytes,
    unsigned width, unsigned height, uint8_t pad, const void **outputs, unsigned count, unsigned *top)
{
    if (!m || m->closing || !rgb || !outputs || !top || m->count != count || !height ||
        width != m->input.format.shape[2] || height > m->input.format.shape[1] ||
        !width || width > bytes / height / 3U) return XIAOTAI_MEDIA_INVALID;
    const unsigned offset = (m->input.format.shape[1] - height) / 2U;
    const size_t stride = m->input.format.row_bytes;
    uint8_t *dest = m->input.data;
    memset(dest, pad, offset * stride);
    for (unsigned y = 0; y < height; ++y) {
        uint8_t *row = dest + (offset + y) * stride;
        memcpy(row, rgb + y * width * 3U, width * 3U);
        if (stride > width * 3U) memset(row + width * 3U, pad, stride - width * 3U);
    }
    const unsigned bottom = offset + height;
    memset(dest + bottom * stride, pad, (m->input.format.shape[1] - bottom) * stride);
    for (unsigned i = 0; i < count; ++i) outputs[i] = NULL;
    if (xiaotai_hal_tensor_run(m->handle, outputs, count)) return XIAOTAI_MEDIA_IO;
    for (unsigned i = 0; i < count; ++i)
        if (!outputs[i]) return XIAOTAI_MEDIA_IO;
    *top = offset;
    return XIAOTAI_MEDIA_OK;
}
