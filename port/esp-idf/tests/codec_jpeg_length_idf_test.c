// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include "bus_host.h"
#include "esp_jpeg_enc.h"
#include "xiaotai/port/codec.h"
#include "xiaotai_mem_host.h"

static _Alignas(16) uint8_t pixels[16 * 16 * 2], staging[sizeof pixels];
static int reported;

void *jpeg_calloc_align(size_t n, int align)
{
    assert(n == sizeof staging && align == 16);
    return staging;
}

void jpeg_free_align(void *p)
{
    assert(p == staging);
}

jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *cfg, jpeg_enc_handle_t *handle)
{
    assert(cfg && handle);
    *handle = &reported;
    return JPEG_ERR_OK;
}

jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t handle)
{
    assert(handle == &reported);
    return JPEG_ERR_OK;
}

/* Vary only the returned length, never write beyond the caller's buffer. */
jpeg_error_t jpeg_enc_process(jpeg_enc_handle_t handle, const uint8_t *in, int n,
                              uint8_t *out, int cap, int *size)
{
    assert(handle == &reported && in && n == (int)sizeof pixels && cap == 4);
    out[0] = out[2] = 0xff;
    out[1] = 0xd8;
    out[3] = 0xd9;
    *size = reported;
    return JPEG_ERR_OK;
}

int main(void)
{
    xiaotai_mem_host_clear();
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    assert(cap && cap->ops);
    const xiaotai_codec_jpeg_ops_t *ops = cap->ops;
    xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_JPEG_ENCODE, XIAOTAI_FORMAT_YUYV, 16, 16, 0, 0};
    xiaotai_buffer_t frame = {.struct_size = sizeof(frame), .bytes = sizeof pixels, .capacity = sizeof pixels,
                              .width = 16, .height = 16, .stride = 32};
    xiaotai_stream_t *stream = NULL;
    uint32_t alignment;
    xiaotai_err_t rc = ops->open_jpeg(&cfg, 80, &stream, &alignment);
    assert(rc == XIAOTAI_OK && stream);

    /* A bad length must not reuse the previous frame or poison the next job. */
    static const struct { int length; xiaotai_err_t result; } cases[] = {
        {4, XIAOTAI_OK}, {0, XIAOTAI_FAIL}, {-1, XIAOTAI_FAIL},
        {5, XIAOTAI_ERR_INVALID_SIZE}, {4, XIAOTAI_OK},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        reported = cases[i].length;
        uint8_t output[4];
        xiaotai_job_t *job = NULL;
        rc = ops->stream.submit(stream, pixels, &frame, NULL, output, sizeof output, &job);
        assert(rc == XIAOTAI_OK && job);
        uint32_t produced = UINT32_MAX;
        xiaotai_err_t result = XIAOTAI_ERR_BUSY;
        rc = ops->stream.wait(job, 0, &result, &produced);
        assert(rc == XIAOTAI_OK && result == cases[i].result);
        assert(produced == (result == XIAOTAI_OK ? sizeof output : 0U));
    }
    rc = ops->stream.close(stream, 0);
    assert(rc == XIAOTAI_OK);
    assert(!xiaotai_mem_host_outstanding());
    return 0;
}
