// SPDX-License-Identifier: MIT
#include "codec_internal.h"
#include "codec_jpeg_internal.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>

static bool external;
bool test_has_external(void) { return external; }

/* No JPEG backend call is permitted on the fallback path. */
xiaotai_err_t codec_jpeg_create(uint32_t w, uint32_t h, uint32_t quality, jpeg_backend_t **out)
{
    (void)w;
    (void)h;
    (void)quality;
    (void)out;
    return XIAOTAI_FAIL;
}

xiaotai_err_t codec_jpeg_process(jpeg_backend_t *e, const uint8_t *input, uint32_t stride,
                                 uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    (void)e;
    (void)input;
    (void)stride;
    (void)output;
    (void)capacity;
    (void)produced;
    return XIAOTAI_FAIL;
}

xiaotai_err_t codec_jpeg_destroy(jpeg_backend_t *e)
{
    (void)e;
    return XIAOTAI_FAIL;
}

uint32_t codec_jpeg_alignment(void)
{
    return 16U;
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = codec_query();
    assert(cap && cap->features == (XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG));
    const xiaotai_codec_aec_ops_t *audio = cap->ops;
    assert(audio->open_aec && !audio->base.open_jpeg);
    xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_JPEG_ENCODE, XIAOTAI_FORMAT_YUYV, 16, 16, 0, 0};
    xiaotai_stream_t *s = (void *)&cfg;
    uint32_t align = 77;
    assert(audio->base.stream.open(&cfg, &s, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s == (void *)&cfg && align == 77);

    external = true;
    const xiaotai_chip_cap_t *video = codec_query();
    assert(video->major == 1 && video->minor >= 5);
    assert(video->features & XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT);
    assert(!(video->features & XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT));
    const xiaotai_codec_aec_ops_t *both = video->ops;
    assert(both->base.open_jpeg && both->open_aec);
    assert(audio->base.stream.open(&cfg, &s, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
    external = false;
    assert(both->base.stream.open(&cfg, &s, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(both->base.open_jpeg(&cfg, 75, &s, &align) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s == (void *)&cfg && align == 77 && !xiaotai_mem_host_allocations());

    cfg.mode = 0;
    assert(audio->base.stream.open(&cfg, &s, &align) == XIAOTAI_ERR_INVALID_ARG);
    cfg.mode = XIAOTAI_CODEC_AEC_CONFIG;
    assert(both->base.stream.open(&cfg, &s, &align) == XIAOTAI_ERR_INVALID_ARG);
    cfg = (xiaotai_stream_config_t){sizeof(cfg), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
    assert(!audio->base.stream.open(&cfg, &s, &align));
    assert(!audio->base.stream.close(s, 0) && !xiaotai_mem_host_outstanding());
    return 0;
}
