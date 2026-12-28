// SPDX-License-Identifier: MIT
/* Optional host encoder. Convert paired camera rows to planar 4:2:0 once
 * per frame in storage reserved at open. No B frames, lookahead or reordering. */
#include "codec_h264_internal.h"
#include "xiaotai/port/mem.h"
#include <string.h>
#include <x264.h>

struct h264_backend {
    x264_t *codec;
    x264_picture_t picture;
    uint8_t planes[];
};

bool codec_h264_available(void) { return true; }

xiaotai_err_t codec_h264_create(const xiaotai_stream_config_t *c, const xiaotai_codec_h264_config_t *a,
                                h264_backend_t **out, uint32_t *input_alignment, uint32_t *output_alignment)
{
    /* x264 accepts an integer target in kbit/s. Never truncate the requested rate. */
    if (c->width > 1920 || c->height > 2032 || a->fps > 255 || a->bitrate_bps % 1000 ||
        a->bitrate_bps > 1000000000U || a->key_interval > INT32_MAX)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    x264_param_t p;
    if (x264_param_default_preset(&p, "ultrafast", "zerolatency")) return XIAOTAI_FAIL;
    p.i_width = (int)c->width;
    p.i_height = (int)c->height;
    p.i_csp = X264_CSP_I420;
    p.i_fps_num = a->fps;
    p.i_fps_den = 1;
    p.i_threads = 1;
    p.i_keyint_max = (int)a->key_interval;
    p.i_scenecut_threshold = 0;
    p.b_repeat_headers = 1;
    p.b_annexb = 1;
    p.vui.i_colmatrix = 6; /* SMPTE 170M / BT.601 */
    p.vui.b_fullrange = 0;
    p.rc.i_rc_method = X264_RC_ABR;
    p.rc.i_bitrate = (int)(a->bitrate_bps / 1000);
    p.rc.i_qp_min = (int)a->min_qp;
    p.rc.i_qp_max = (int)a->max_qp;
    p.i_log_level = X264_LOG_ERROR;
    uint32_t pixels = c->width * c->height;
    h264_backend_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*e) + pixels * 3 / 2);
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->codec = x264_encoder_open(&p);
    if (!e->codec) {
        xiaotai_mem_free(e);
        return XIAOTAI_ERR_NO_MEM;
    }
    x264_picture_init(&e->picture);
    x264_image_t *img = &e->picture.img;
    img->i_csp = X264_CSP_I420;
    img->i_plane = 3;
    img->plane[0] = e->planes;
    img->plane[1] = e->planes + pixels;
    img->plane[2] = img->plane[1] + pixels / 4;
    img->i_stride[0] = (int)c->width;
    img->i_stride[1] = img->i_stride[2] = (int)c->width / 2;
    *input_alignment = *output_alignment = 2;
    *out = e;
    return XIAOTAI_OK;
}

xiaotai_err_t codec_h264_process(h264_backend_t *e, const uint8_t *input, const xiaotai_buffer_t *b,
                                 bool idr, uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    x264_image_t *img = &e->picture.img;
    for (uint32_t y = 0; y < b->height; ++y) {
        uint8_t *luma = img->plane[0] + y * b->width;
        uint8_t *chroma = img->plane[1 + y % 2] + (y / 2) * (b->width / 2);
        for (uint32_t x = 0; x < b->width; x += 2, input += 3) {
            chroma[x / 2] = input[0];
            luma[x] = input[1];
            luma[x + 1] = input[2];
        }
    }
    e->picture.i_type = idr ? X264_TYPE_IDR : X264_TYPE_P;
    e->picture.i_pts++;
    x264_picture_t encoded;
    x264_nal_t *units;
    int count;
    int n = x264_encoder_encode(e->codec, &units, &count, &e->picture, &encoded);
    if (n <= 0 || !count) return XIAOTAI_FAIL;
    if ((uint32_t)n > capacity) return XIAOTAI_ERR_INVALID_SIZE;
    /* x264 guarantees contiguous payloads until the next encode. */
    memcpy(output, units[0].p_payload, (size_t)n);
    *produced = (uint32_t)n;
    return XIAOTAI_OK;
}

xiaotai_err_t codec_h264_destroy(h264_backend_t *e)
{
    x264_encoder_close(e->codec);
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}
