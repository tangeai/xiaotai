// SPDX-License-Identifier: MIT
/* Verify xiaotai_hal_live_prepare() triggers xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG)
 * after HAL init succeeds: succeeds on OK, silently ignores NOT_SUPPORTED, and
 * logs without blocking screen bring-up on transient prewarm errors. */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/live_assembly.h"
#include "video_decoder_internal.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

extern void xiaotai_hal_live_test_stop(void);

static int s_board_inited;
static int s_panel_opened;
static int s_backlight_percent;
static int s_prewarm_calls;
static xiaotai_codec_t s_prewarm_codec;
static xiaotai_err_t s_prewarm_result;

static xiaotai_err_t panel_open(void *self, xiaotai_display_handles_t *handles)
{
    (void)self;
    if (handles) memset(handles, 0, sizeof(*handles));
    ++s_panel_opened;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_present(void *self, const xiaotai_rect_t *area, const void *pixels)
{
    (void)self;
    (void)area;
    (void)pixels;
    return XIAOTAI_OK;
}

static xiaotai_err_t panel_backlight(void *self, uint8_t percent)
{
    (void)self;
    s_backlight_percent = (int)percent;
    return XIAOTAI_OK;
}

static const xiaotai_display_t s_display = {
    .desc = {
        .width = 64U,
        .height = 48U,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .render = XIAOTAI_RENDER_PARTIAL,
        .transfer_pixels = 64U * 16U,
    },
    .open = panel_open,
    .set_backlight = panel_backlight,
    .present = panel_present,
};

static xiaotai_err_t board_init(void *ctx)
{
    (void)ctx;
    s_board_inited = 1;
    return XIAOTAI_OK;
}

static const xiaotai_display_t *board_display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0U ? &s_display : NULL;
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "prewarm-test", .revision = "v1"},
    .init = board_init,
    .display = board_display,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

xiaotai_err_t xt_video_decoder_query(xiaotai_codec_t codec, xt_video_decoder_caps_t *caps)
{
    (void)codec;
    (void)caps;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xt_video_decoder_prewarm(xiaotai_codec_t codec)
{
    /* HAL must already be initialized before prewarm runs. */
    assert(s_board_inited == 1);
    ++s_prewarm_calls;
    s_prewarm_codec = codec;
    return s_prewarm_result;
}

xiaotai_err_t xt_video_decoder_open(const xt_video_decoder_config_t *config, xt_video_decoder_t **out)
{
    (void)config;
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xt_video_decoder_decode(xt_video_decoder_t *device, const uint8_t *bitstream, size_t size,
                                      xt_video_decoder_frame_t *frame)
{
    (void)device;
    (void)bitstream;
    (void)size;
    (void)frame;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xt_video_decoder_close(xt_video_decoder_t *device)
{
    (void)device;
    return XIAOTAI_OK;
}

int main(void)
{
    const xiaotai_err_t results[3] = {
        XIAOTAI_OK,
        XIAOTAI_ERR_NOT_SUPPORTED,
        XIAOTAI_ERR_NO_MEM,
    };
    for (int i = 0; i < 3; ++i) {
        s_prewarm_calls = 0;
        s_prewarm_codec = XIAOTAI_CODEC_NONE;
        s_prewarm_result = results[i];
        s_panel_opened = 0;
        s_backlight_percent = 0;

        uint32_t needs = 0U;
        xiaotai_live_display_t out = {0};
        assert(xiaotai_hal_live_prepare(&needs, &out) == XIAOTAI_OK);
        assert(s_prewarm_calls == 1);
        assert(s_prewarm_codec == XIAOTAI_CODEC_JPEG);
        assert(s_panel_opened == 1);
        assert(s_backlight_percent == 100);
        assert(out.width == 64U && out.height == 48U && out.present != NULL);
        xiaotai_hal_live_test_stop();
    }

    puts("hal_live_display_prewarm: ok");
    return 0;
}
