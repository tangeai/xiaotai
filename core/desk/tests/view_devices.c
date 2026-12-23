// SPDX-License-Identifier: MIT
/* Host devices and RTC sink for the real view pipeline and live pump. */
#include "../../media/tests/camera_fixture.h"
#include "../../media/src/encoder.h"
#include "../../../net/api/src/cloud_rtc_internal.h"
#include <stdatomic.h>
#include <string.h>

static atomic_uint sent;
static bool native_jpeg;

void view_use_jpeg(void)
{
    native_jpeg = true;
    atomic_store(&sent, 0);
}
static uint64_t bound;

unsigned view_video_frames(void) { return atomic_load(&sent); }

static xiaotai_frame_result_t send_frame(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    assert(generation == bound);
    if (frame->format == (native_jpeg ? XIAOTAI_FRAME_MJPEG : XIAOTAI_FRAME_H264)) atomic_fetch_add(&sent, 1U);
    return XIAOTAI_FRAME_OK;
}

void view_assert_inactive(uint64_t generation)
{
    assert(xiaotai_media_take(generation, XIAOTAI_FRAME_VIDEO, send_frame) == XIAOTAI_FRAME_INACTIVE);
}

bool cloud_rtc_live_is_owner_thread(void) { return false; }
bool cloud_rtc_live_is_connected(uint64_t g) { return g == bound; }
bool cloud_rtc_live_is_stopping(uint64_t g) { return g != bound; }
void cloud_rtc_live_set_notify(void (*notify)(void)) { (void)notify; }

xiaotai_err_t cloud_rtc_live_bind(uint64_t g, const xiaotai_cloud_media_bridge_options *options,
                                  xiaotai_frame_sink_t *uplink)
{
    assert(options->audio_stream == 10 && options->video_stream == 11);
    bound = g;
    *uplink = send_frame;
    return XIAOTAI_OK;
}

static xiaotai_err_t ok(void *p)
{
    (void)p;
    return XIAOTAI_OK;
}
static xiaotai_err_t record(void *p, void *data, size_t n, size_t *got)
{
    memset(data, 0, n);
    *got = n;
    xiaotai_delay_ms(1);
    return ok(p);
}
static const xiaotai_audio_input_t *mic(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t m = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100},
        .open = ok,
        .close = ok,
        .read = record};
    return i ? NULL : &m;
}

const xiaotai_board_ops_t *__real_xiaotai_board_selected(void);
const xiaotai_board_ops_t *__wrap_xiaotai_board_selected(void)
{
    static xiaotai_board_ops_t board;
    board = *__real_xiaotai_board_selected();
    board.audio_input = mic;
    return &board;
}

struct media_encoder { unsigned timestamp; };

static xiaotai_err_t open_codec(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                                xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    static media_encoder_t codec;
    assert(mode && desc && profile == XIAOTAI_H264_LIVE);
    *out = &codec;
    return XIAOTAI_OK;
}

static xiaotai_err_t encode(media_encoder_t *codec, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *frame)
{
    static const uint8_t key[] = {0, 0, 0, 1, 0x67, 1, 0, 0, 1, 0x68, 1, 0, 0, 1, 0x65, 9};
    (void)force;
    assert(raw->format == XIAOTAI_CAMERA_YUV422);
    xiaotai_delay_ms(10);
    codec->timestamp += 10;
    *frame = (xiaotai_media_frame_t){XIAOTAI_FRAME_H264, key, sizeof key, codec->timestamp, true};
    return XIAOTAI_OK;
}

static xiaotai_err_t release(media_encoder_t *codec, const xiaotai_media_frame_t *frame)
{
    assert(frame);
    return ok(codec);
}

static xiaotai_err_t close_codec(media_encoder_t *codec) { return ok(codec); }

static xiaotai_err_t query_codec(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    assert(mode && desc);
    return XIAOTAI_OK;
}

const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode)
{
    static const media_encoder_ops_t ops = {XIAOTAI_CAMERA_YUV422, query_codec, open_codec, encode, release, close_codec};
    return !native_jpeg && mode == XIAOTAI_VIDEO_H264 ? &ops : NULL;
}

void view_devices_init(void) { assert(xiaotai_hal_init() == XIAOTAI_OK); }
