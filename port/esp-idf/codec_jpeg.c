// SPDX-License-Identifier: MIT
#include "codec_jpeg_internal.h"
#include "xiaotai/port/mem.h"
#include <limits.h>
#include <string.h>
#include "esp_jpeg_common.h"
#include "esp_jpeg_enc.h"

#define INPUT_ALIGNMENT 16U

struct jpeg_backend {
    jpeg_enc_handle_t handle;
    uint8_t *staging;
    uint32_t row, height;
};

static xiaotai_err_t from_jpeg(jpeg_error_t err)
{
    switch (err) {
    case JPEG_ERR_OK: return XIAOTAI_OK;
    case JPEG_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case JPEG_ERR_INVALID_PARAM: return XIAOTAI_ERR_INVALID_ARG;
    case JPEG_ERR_UNSUPPORT_FMT:
    case JPEG_ERR_UNSUPPORT_STD: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

uint32_t codec_jpeg_alignment(void)
{
    return INPUT_ALIGNMENT;
}

static void free_backend(jpeg_backend_t *e)
{
    if (e->staging) jpeg_free_align(e->staging);
    xiaotai_mem_free(e);
}

xiaotai_err_t codec_jpeg_destroy(jpeg_backend_t *e)
{
    if (!e) return XIAOTAI_OK;
    xiaotai_err_t err = e->handle ? from_jpeg(jpeg_enc_close(e->handle)) : XIAOTAI_OK;
    if (err) return err;
    free_backend(e);
    return XIAOTAI_OK;
}

xiaotai_err_t codec_jpeg_create(uint32_t width, uint32_t height, uint32_t quality, jpeg_backend_t **out)
{
    if (!out || !width || !height) return XIAOTAI_ERR_INVALID_ARG;
    if (width > INT_MAX / 2U / height) return XIAOTAI_ERR_INVALID_SIZE;
    jpeg_backend_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->row = width * 2;
    e->height = height;
    /* Reserve the fallback before accepting any caller-owned frame. */
    e->staging = jpeg_calloc_align(e->row * e->height, INPUT_ALIGNMENT);
    if (!e->staging) {
        xiaotai_mem_free(e);
        return XIAOTAI_ERR_NO_MEM;
    }
    jpeg_enc_config_t native = DEFAULT_JPEG_ENC_CONFIG();
    native.width = (int)width;
    native.height = (int)height;
    native.src_type = JPEG_PIXEL_FORMAT_YCbYCr;
    native.subsampling = JPEG_SUBSAMPLE_420;
    native.quality = (uint8_t)quality;
    native.rotate = JPEG_ROTATE_0D;
    native.task_enable = false;
    xiaotai_err_t err = from_jpeg(jpeg_enc_open(&native, &e->handle));
    if (err || !e->handle) {
        /* Unlike a live stream, a failed open has no owner to retry close. */
        if (codec_jpeg_destroy(e)) {
            free_backend(e);
            return XIAOTAI_ERR_INVALID_STATE;
        }
        return err ? err : XIAOTAI_FAIL;
    }
    *out = e;
    return XIAOTAI_OK;
}

xiaotai_err_t codec_jpeg_process(jpeg_backend_t *e, const uint8_t *input, uint32_t stride,
                                 uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    if (capacity > INT_MAX || stride < e->row ||
        e->height - 1U > (UINT32_MAX - e->row) / stride) return XIAOTAI_ERR_INVALID_SIZE;
    if ((uintptr_t)input % INPUT_ALIGNMENT || stride != e->row) {
        for (uint32_t y = 0; y < e->height; ++y)
            memcpy(e->staging + y * e->row, input + y * stride, e->row);
        input = e->staging;
    }
    int size = 0;
    jpeg_error_t err = jpeg_enc_process(e->handle, input, (int)(e->row * e->height), output, (int)capacity, &size);
    if (err == JPEG_ERR_NO_MEM || size > (int)capacity) return XIAOTAI_ERR_INVALID_SIZE;
    if (err != JPEG_ERR_OK) return from_jpeg(err);
    if (size <= 0) return XIAOTAI_FAIL;
    *produced = (uint32_t)size;
    return XIAOTAI_OK;
}
