// SPDX-License-Identifier: MIT
#include "codec_jpeg_internal.h"
#include "xiaotai/port/mem.h"
#include <setjmp.h>
#include <stdio.h>
#include <jpeglib.h>
#include <jerror.h>

struct jpeg_backend {
    struct jpeg_compress_struct codec;
    struct jpeg_error_mgr errors;
    struct jpeg_destination_mgr destination;
    jmp_buf recovery;
    xiaotai_err_t failure;
    bool exhausted;
    uint8_t sentinel;
    uint8_t row[];
};

static void failed(j_common_ptr c)
{
    jpeg_backend_t *e = c->client_data;
    e->failure = c->err->msg_code == JERR_OUT_OF_MEMORY ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
    longjmp(e->recovery, 1);
}

static void ready(j_compress_ptr c) { (void)c; }

/* libjpeg may request the next byte even for an exact fit. */
static boolean full(j_compress_ptr c)
{
    jpeg_backend_t *e = c->client_data;
    if (e->exhausted) {
        e->failure = XIAOTAI_ERR_INVALID_SIZE;
        longjmp(e->recovery, 1);
    }
    e->exhausted = true;
    c->dest->next_output_byte = &e->sentinel;
    c->dest->free_in_buffer = 1;
    return TRUE;
}

uint32_t codec_jpeg_alignment(void)
{
    return 1U;
}

xiaotai_err_t codec_jpeg_destroy(jpeg_backend_t *e)
{
    jpeg_destroy_compress(&e->codec);
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

xiaotai_err_t codec_jpeg_create(uint32_t width, uint32_t height, uint32_t quality, jpeg_backend_t **out)
{
    if (width > JPEG_MAX_DIMENSION || height > JPEG_MAX_DIMENSION) return XIAOTAI_ERR_NOT_SUPPORTED;
    jpeg_backend_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*e) + width * 3);
    if (!e) return XIAOTAI_ERR_NO_MEM;
    j_compress_ptr c = &e->codec;
    c->err = jpeg_std_error(&e->errors);
    c->err->error_exit = failed;
    c->client_data = e;
    if (setjmp(e->recovery)) {
        xiaotai_err_t err = e->failure;
        codec_jpeg_destroy(e);
        return err;
    }
    jpeg_create_compress(c);
    c->image_width = width;
    c->image_height = height;
    c->input_components = 3;
    c->in_color_space = JCS_YCbCr;
    jpeg_set_defaults(c); /* YCbCr defaults to 2x2 luma and 1x1 chroma. */
    jpeg_set_quality(c, (int)quality, TRUE);
    c->dest = &e->destination;
    c->dest->init_destination = ready;
    c->dest->empty_output_buffer = full;
    c->dest->term_destination = ready;
    *out = e;
    return XIAOTAI_OK;
}

xiaotai_err_t codec_jpeg_process(jpeg_backend_t *e, const uint8_t *input, uint32_t stride,
                                 uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    j_compress_ptr c = &e->codec;
    if (setjmp(e->recovery)) {
        jpeg_abort_compress(c);
        return e->failure;
    }
    e->exhausted = false;
    c->dest->next_output_byte = output;
    c->dest->free_in_buffer = capacity;
    jpeg_start_compress(c, TRUE);
    while (c->next_scanline < c->image_height) {
        const uint8_t *p = input + c->next_scanline * stride;
        for (uint32_t x = 0; x < c->image_width; x += 2, p += 4) {
            uint8_t *pair = e->row + x * 3;
            pair[0] = p[0];
            pair[3] = p[2];
            pair[1] = pair[4] = p[1];
            pair[2] = pair[5] = p[3];
        }
        JSAMPROW row = e->row;
        jpeg_write_scanlines(c, &row, 1);
    }
    jpeg_finish_compress(c);
    *produced = e->exhausted ? capacity : capacity - (uint32_t)c->dest->free_in_buffer;
    return XIAOTAI_OK;
}
