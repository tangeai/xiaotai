// SPDX-License-Identifier: MIT
/* xiaotai/hal.h over a stub board (xiaotai/board_ops.h): bring-up once and
 * remembered, queries gated until it succeeded, roles, output claims, needs
 * derived from the parts and the capability check that stops on a missing
 * part. Built twice: HAL_TEST_FAIL makes the board's init() fail. */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal.h"
#include "xiaotai/hal_audio_aec.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/hal_tensor.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

_Static_assert(XIAOTAI_CAMERA_FULL_RANGE == 1U && XIAOTAI_CAMERA_OUTPUT_1280X720 == 2U &&
               XIAOTAI_CAMERA_OUTPUT_960X720 == 4U && XIAOTAI_CAMERA_OUTPUT_720X960 == 8U,
               "exact encoded dimensions leave legacy flags intact");

/* Host ABI before the optional screen and key declarations. */
_Static_assert(sizeof(xiaotai_display_desc_t) == 28 && offsetof(xiaotai_display_desc_t, flags) == 24,
               "display descriptor layout changed");
_Static_assert(offsetof(xiaotai_input_desc_t, role) == sizeof(void *) &&
               offsetof(xiaotai_input_desc_t, events) == 2 * sizeof(void *), "input layout changed");
_Static_assert(XIAOTAI_KEY_NAME_NONE == 0, "zero must not bind a key");
_Static_assert(XIAOTAI_DISPLAY_SCREEN_COUNT(0) == 1, "legacy display has one screen");
_Static_assert(XIAOTAI_DISPLAY_SCREEN_COUNT(XIAOTAI_DISPLAY_SCREENS(65536)) == 65536, "screen count range");
_Static_assert((XIAOTAI_DISPLAY_FULL_UI_MASK & 0x3fu) == 0 &&
               (XIAOTAI_DISPLAY_FULL_UI_LIMITED & XIAOTAI_DISPLAY_FULL_UI_CAPABLE) == 0,
               "full UI flags must leave existing render flags alone");
_Static_assert(XIAOTAI_DISPLAY_SCREEN_COUNT(XIAOTAI_DISPLAY_SCREENS(2) | XIAOTAI_DISPLAY_FULL_UI_CAPABLE |
                                            XIAOTAI_DISPLAY_EVEN_ROWS) == 2, "independent display flags");

static int s_init_calls;
static int s_nested_result = -2;
static const xiaotai_display_t *s_display_during_init = (const xiaotai_display_t *)1;
static const xiaotai_touch_t *s_touch_during_init = (const xiaotai_touch_t *)1;
static bool s_display_legacy_touch = true;
static bool s_standalone_touch_present;
static int s_touch_open_calls;
static int s_touch_close_calls;

static xiaotai_err_t stub_touch_open(void *self)
{
    assert(self == &s_touch_open_calls);
    ++s_touch_open_calls;
    return XIAOTAI_OK;
}

static xiaotai_err_t stub_touch_read(void *self, xiaotai_touch_point_t *points, size_t capacity, size_t *count)
{
    assert(self == &s_touch_open_calls);
    if (!points || !count || capacity == 0) return XIAOTAI_ERR_INVALID_ARG;
    points[0].x = 120;
    points[0].y = 80;
    *count = 1;
    return XIAOTAI_OK;
}

static xiaotai_err_t stub_touch_close(void *self)
{
    assert(self == &s_touch_open_calls);
    ++s_touch_close_calls;
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t s_mic = {.desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = 16000, .channels = 1}};
static const xiaotai_audio_output_t s_speaker = {.desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = 16000}};
static const xiaotai_display_t s_screen_legacy_touch = {.desc = {.width = 480, .height = 480, .touch = true}};
static const xiaotai_display_t s_screen_no_touch = {.desc = {.width = 320, .height = 160, .touch = false}};
static const xiaotai_touch_t s_touch = {
    .desc = {.width = 320, .height = 240, .max_points = 1},
    .open = stub_touch_open,
    .read = stub_touch_read,
    .close = stub_touch_close,
    .self = &s_touch_open_calls,
};
static const xiaotai_input_t s_inputs[] = {
    {.desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "main"}},
    {.desc = {.kind = XIAOTAI_INPUT_SLIDER, .role = "volume"}},
    {.desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "volume_up"}},
    {.desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = "volume_down"}},
};
static const xiaotai_output_t s_outputs[] = {
    {.desc = {.kind = XIAOTAI_OUTPUT_LIGHT, .role = "status"}},
    {.desc = {.kind = XIAOTAI_OUTPUT_RELAY, .role = "door.front"}},
};
static const xiaotai_measurement_t s_room = {.desc = {.kind = XIAOTAI_MEASURE_TEMPERATURE, .role = "room"}};

static xiaotai_err_t board_init(void *ctx)
{
    assert(ctx == &s_init_calls);
    ++s_init_calls;
    /* Re-entry and queries while the bring-up runs. */
    s_nested_result = xiaotai_hal_init();
    s_display_during_init = xiaotai_hal_display(0);
    s_touch_during_init = xiaotai_hal_touch(0);
#ifdef HAL_TEST_FAIL
    return XIAOTAI_FAIL;
#else
    return XIAOTAI_OK;
#endif
}

static const xiaotai_audio_input_t *board_mic(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_mic : NULL;
}

static const xiaotai_audio_output_t *board_speaker(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_speaker : NULL;
}

static const xiaotai_display_t *board_display(void *ctx, size_t index)
{
    (void)ctx;
    if (index != 0) return NULL;
    return s_display_legacy_touch ? &s_screen_legacy_touch : &s_screen_no_touch;
}

static const xiaotai_touch_t *board_touch(void *ctx, size_t index)
{
    (void)ctx;
    return (index == 0 && s_standalone_touch_present) ? &s_touch : NULL;
}

static const xiaotai_input_t *board_input(void *ctx, size_t index)
{
    (void)ctx;
    return index < sizeof(s_inputs) / sizeof(s_inputs[0]) ? &s_inputs[index] : NULL;
}

static const xiaotai_output_t *board_output(void *ctx, size_t index)
{
    (void)ctx;
    return index < sizeof(s_outputs) / sizeof(s_outputs[0]) ? &s_outputs[index] : NULL;
}

static const xiaotai_measurement_t *board_measurement(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? &s_room : NULL;
}

static void board_report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "pmu=ok");
    write(write_ctx, "i2c0=idle");
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "test-board", .revision = "v1"},
    .init = board_init,
    .audio_input = board_mic,
    .audio_output = board_speaker,
    .display = board_display,
    .input = board_input,
    .output = board_output,
    /* No camera and no network: the capability check must notice. */
    .measurement = board_measurement,
    .report = board_report,
    .ctx = &s_init_calls,
    .touch = board_touch,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

static int s_lines;
static void count_line(void *ctx, const char *line)
{
    assert(ctx == &s_lines && line && *line);
    ++s_lines;
}

static void before_init(void)
{
    xiaotai_board_identity_t identity = {0};
    xiaotai_hal_identity(&identity);
    assert(identity.model && strcmp(identity.model, "test-board") == 0);
    xiaotai_hal_identity(NULL);
    assert(!xiaotai_hal_audio_input(0) && !xiaotai_hal_display(0) && !xiaotai_hal_touch(0) &&
           !xiaotai_hal_input_by_role("main"));
    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 0);
    assert(xiaotai_hal_needs() == 0);
    uint32_t missing = 0;
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY, &missing) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(missing == XIAOTAI_NEED_DISPLAY);
    assert(xiaotai_hal_require(0, &missing) == XIAOTAI_OK && missing == 0);
}

static void claims(void)
{
    static xiaotai_output_claim_t bad = {.family = "door.front", .owner = "lock"};
    static xiaotai_output_claim_t empty_owner = {.family = "door", .owner = ""};
    static xiaotai_output_claim_t door = {.family = "door", .owner = "lock"};
    static xiaotai_output_claim_t again = {.family = "door", .owner = "lock"};
    static xiaotai_output_claim_t rival = {.family = "door", .owner = "alarm"};
    assert(xiaotai_hal_output_claim(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&bad) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&empty_owner) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_output_claim(&door) == XIAOTAI_OK);
    assert(xiaotai_hal_output_claim(&again) == XIAOTAI_OK);
    assert(xiaotai_hal_output_claim(&rival) == XIAOTAI_ERR_INVALID_STATE);
    assert(strcmp(xiaotai_hal_output_owner(&s_outputs[1]), "lock") == 0);
    assert(xiaotai_hal_output_owner(&s_outputs[0]) == NULL);
    assert(xiaotai_hal_output_owner(NULL) == NULL);
}

#ifndef HAL_TEST_FAIL
static int s_keyframe_requests;

static xiaotai_err_t stub_cam_request_keyframe(void *self)
{
    assert(self == &s_keyframe_requests);
    ++s_keyframe_requests;
    return XIAOTAI_OK;
}

static void camera_h264_contract(void)
{
    const uint32_t raw_formats =
        XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_RGB565 | XIAOTAI_CAMERA_YUV420_PAIRED;
    assert(XIAOTAI_CAMERA_H264 == (1u << 4));
    assert((XIAOTAI_CAMERA_H264 & raw_formats) == 0u);

    /* Existing cameras zero-initialize optional request_keyframe to NULL and frame.key to false. */
    const xiaotai_camera_t legacy_cam = {.desc = {.formats = XIAOTAI_CAMERA_YUV422}};
    assert(legacy_cam.request_keyframe == NULL);
    const xiaotai_camera_frame_t raw_frame = {.format = XIAOTAI_CAMERA_YUV422};
    assert(!raw_frame.key);

    /* Direct H.264 camera advertises XIAOTAI_CAMERA_H264, keyframe flag and optional request_keyframe. */
    const xiaotai_camera_t h264_cam = {
        .desc = {.formats = XIAOTAI_CAMERA_H264, .max_width = 640, .max_height = 480},
        .self = &s_keyframe_requests,
        .request_keyframe = stub_cam_request_keyframe,
    };
    const xiaotai_camera_frame_t idr_frame = {
        .width = 640, .height = 480, .format = XIAOTAI_CAMERA_H264, .key = true,
    };
    assert((h264_cam.desc.formats & XIAOTAI_CAMERA_H264) != 0u);
    assert(h264_cam.request_keyframe != NULL);
    assert(h264_cam.request_keyframe(h264_cam.self) == XIAOTAI_OK && s_keyframe_requests == 1);
    assert(idr_frame.key);
}

static void ready(void)
{
    assert(xiaotai_hal_audio_input(0) == &s_mic && !xiaotai_hal_audio_input(1));
    assert(xiaotai_hal_audio_output(0) == &s_speaker);
    assert(xiaotai_hal_display(0) == &s_screen_legacy_touch);
    assert((xiaotai_hal_display(0)->desc.flags & XIAOTAI_DISPLAY_FULL_UI_MASK) == 0);
    assert(!xiaotai_hal_touch(0));
    assert(!xiaotai_hal_camera(0) && !xiaotai_hal_network(0));
    assert(xiaotai_hal_input_by_role("main") == &s_inputs[0]);
    assert(xiaotai_hal_input_by_role("volume") == &s_inputs[1]);
    assert(xiaotai_hal_input_by_role("volume_up") == &s_inputs[2]);
    assert(xiaotai_hal_input_by_role("volume_down") == &s_inputs[3]);
    assert(!xiaotai_hal_input_by_role("vol_down")); /* no implicit alias */
    assert(xiaotai_hal_input_by_role("absent") == NULL && xiaotai_hal_input_by_role(NULL) == NULL);
    assert(xiaotai_hal_output_by_role("door.front") == &s_outputs[1]);
    assert(xiaotai_hal_measurement_by_role("room") == &s_room);

    const uint32_t expected_base = XIAOTAI_NEED_AUDIO_IN | XIAOTAI_NEED_PCM_IN | XIAOTAI_NEED_AUDIO_OUT |
                                   XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_KEY | XIAOTAI_NEED_LIGHT |
                                   XIAOTAI_NEED_RELAY | XIAOTAI_NEED_DOOR_LOCK;
    /* Legacy display->desc.touch keeps satisfying XIAOTAI_NEED_TOUCH. */
    assert(xiaotai_hal_needs() == (expected_base | XIAOTAI_NEED_TOUCH));

    /* Independent touch part satisfies XIAOTAI_NEED_TOUCH even when display->desc.touch is false. */
    s_display_legacy_touch = false;
    s_standalone_touch_present = true;
    const xiaotai_touch_t *touch = xiaotai_hal_touch(0);
    assert(touch == &s_touch && !xiaotai_hal_touch(1));
    assert(xiaotai_hal_display(0) == &s_screen_no_touch && !xiaotai_hal_display(0)->desc.touch);
    assert(xiaotai_hal_needs() == (expected_base | XIAOTAI_NEED_TOUCH));
    xiaotai_touch_point_t pt = {0};
    size_t count = 0;
    assert(touch->open(touch->self) == XIAOTAI_OK && s_touch_open_calls == 1);
    assert(touch->read(touch->self, &pt, 1, &count) == XIAOTAI_OK && count == 1 && pt.x == 120 && pt.y == 80);
    assert(touch->close(touch->self) == XIAOTAI_OK && s_touch_close_calls == 1);

    /* Touchless board: neither display->desc.touch nor xiaotai_hal_touch(0) is present. */
    s_standalone_touch_present = false;
    assert(!xiaotai_hal_touch(0));
    assert(xiaotai_hal_needs() == expected_base);

    /* Restore legacy display touch for remaining assertions. */
    s_display_legacy_touch = true;
    assert(xiaotai_hal_needs() == (expected_base | XIAOTAI_NEED_TOUCH));

    uint32_t missing = 1;
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_AUDIO_IN, &missing) == XIAOTAI_OK && missing == 0);
    /* A product that needs a camera and a network on this board stops here. */
    assert(xiaotai_hal_require(XIAOTAI_NEED_DISPLAY | XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_NETWORK, &missing) ==
           XIAOTAI_ERR_NOT_SUPPORTED);
    assert(missing == (XIAOTAI_NEED_CAMERA | XIAOTAI_NEED_NETWORK));
    assert(xiaotai_hal_require(XIAOTAI_NEED_CAMERA, NULL) == XIAOTAI_ERR_NOT_SUPPORTED);

    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 2);
    xiaotai_hal_report(NULL, NULL);
    camera_h264_contract();
}
#else
static void failed(void)
{
    assert(!xiaotai_hal_audio_input(0) && !xiaotai_hal_display(0) && !xiaotai_hal_touch(0) &&
           !xiaotai_hal_output_by_role("door.front"));
    assert(xiaotai_hal_needs() == 0);
    xiaotai_hal_report(count_line, &s_lines);
    assert(s_lines == 0);
    xiaotai_board_identity_t identity = {0};
    xiaotai_hal_identity(&identity);
    assert(strcmp(identity.model, "test-board") == 0);
}
#endif

int main(void)
{
    xiaotai_hal_tensor_input_t input = {0};
    xiaotai_hal_tensor_format_t desc = {0};
    xiaotai_hal_tensor_t *stub = (xiaotai_hal_tensor_t *)(void *)&input;
    const void *slot = NULL;
    assert(xiaotai_hal_tensor_open(0, &stub, NULL, &desc, 1) == XIAOTAI_ERR_INVALID_ARG && !stub);
    assert(xiaotai_hal_tensor_open(0, NULL, &input, &desc, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_tensor_open(0, &stub, &input, &desc, 0) == XIAOTAI_ERR_INVALID_ARG && !stub);
    assert(xiaotai_hal_tensor_open(0, &stub, &input, &desc, 1) == XIAOTAI_ERR_NOT_SUPPORTED && !stub);
    assert(xiaotai_hal_tensor_run(NULL, &slot, 1) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_tensor_close(NULL) == XIAOTAI_ERR_INVALID_ARG);
    stub = (xiaotai_hal_tensor_t *)(void *)&input;
    assert(xiaotai_hal_tensor_run(stub, &slot, 1) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_tensor_close(stub) == XIAOTAI_ERR_NOT_SUPPORTED);
    before_init();
#ifdef HAL_TEST_FAIL
    const xiaotai_err_t expected = XIAOTAI_FAIL;
#else
    const xiaotai_err_t expected = XIAOTAI_OK;
#endif
    assert(xiaotai_hal_init() == expected);
    assert(s_init_calls == 1);
    assert(s_nested_result == XIAOTAI_ERR_INVALID_STATE);
    assert(s_display_during_init == NULL);
    assert(s_touch_during_init == NULL);
    assert(xiaotai_hal_init() == expected && s_init_calls == 1);
#ifdef HAL_TEST_FAIL
    failed();
#else
    ready();
#endif
    /* The ordinary host build must never advertise the test backend. */
    const xiaotai_hal_audio_aec_config_t config = {16000, 16};
    xiaotai_hal_audio_aec_caps_t caps;
    xiaotai_hal_audio_aec_t *stream = (xiaotai_hal_audio_aec_t *)1;
    const int unavailable = expected == XIAOTAI_OK ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_INVALID_STATE;
    assert(xiaotai_hal_audio_aec_query(&config, &caps) == unavailable);
    assert(xiaotai_hal_audio_aec_open(&config, &stream) == unavailable && !stream);
    xiaotai_hal_video_decoder_caps_t vdec_caps;
    const xiaotai_hal_video_decoder_config_t vdec_cfg = {
        .codec = XIAOTAI_CODEC_JPEG, .output_pixel = XIAOTAI_PIXEL_RGB565,
    };
    xiaotai_hal_video_decoder_t *vdec = (xiaotai_hal_video_decoder_t *)1;
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &vdec_caps) == unavailable);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == unavailable);
    assert(xiaotai_hal_video_decoder_open(&vdec_cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_open(NULL, &vdec) == XIAOTAI_ERR_INVALID_ARG && !vdec);
    vdec = (xiaotai_hal_video_decoder_t *)1;
    assert(xiaotai_hal_video_decoder_open(&vdec_cfg, &vdec) == unavailable && !vdec);
    assert(xiaotai_hal_video_decoder_close(NULL) == XIAOTAI_ERR_INVALID_ARG);
    claims();
    puts("hal: ok");
    return 0;
}
