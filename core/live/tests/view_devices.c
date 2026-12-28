// SPDX-License-Identifier: MIT
/* Host devices and RTC sink for the real view pipeline and live pump. */
#include "../../media/tests/camera_fixture.h"
#include "../../media/src/encoder.h"
#include "../../../net/api/src/cloud_rtc_internal.h"
#include <stdatomic.h>
#include <string.h>

static atomic_uint sent;
static atomic_uint audio_sent;
static atomic_uint spk_writes;
static atomic_uint spk_nonzero_pcm;
static atomic_uint spk_opens;
static atomic_uint spk_closes;
static atomic_uint spk_volume;
static atomic_bool spk_muted;
static atomic_bool spk_enabled;
static atomic_bool spk_present = true;
static bool native_jpeg;
static xiaotai_frame_sink_t bound_downlink;

void view_use_jpeg(void)
{
    native_jpeg = true;
    atomic_store(&sent, 0);
}
void view_reset_media_stats(void)
{
    native_jpeg = false;
    atomic_store(&sent, 0);
    atomic_store(&audio_sent, 0);
    atomic_store(&spk_writes, 0);
    atomic_store(&spk_nonzero_pcm, 0);
    atomic_store(&spk_opens, 0);
    atomic_store(&spk_closes, 0);
    atomic_store(&spk_volume, 0);
    atomic_store(&spk_muted, false);
    atomic_store(&spk_enabled, false);
    atomic_store(&spk_present, true);
    bound_downlink = NULL;
}
void view_set_speaker_present(bool present) { atomic_store(&spk_present, present); }
static uint64_t bound;

unsigned view_video_frames(void) { return atomic_load(&sent); }
unsigned view_audio_frames(void) { return atomic_load(&audio_sent); }
unsigned view_speaker_writes(void) { return atomic_load(&spk_writes); }
unsigned view_speaker_nonzero_pcm(void) { return atomic_load(&spk_nonzero_pcm); }
unsigned view_speaker_volume(void) { return atomic_load(&spk_volume); }
bool view_speaker_muted(void) { return atomic_load(&spk_muted); }
bool view_speaker_enabled(void) { return atomic_load(&spk_enabled); }
unsigned view_speaker_opens(void) { return atomic_load(&spk_opens); }
unsigned view_speaker_closes(void) { return atomic_load(&spk_closes); }

xiaotai_frame_result_t view_inject_downlink_pcma(uint64_t generation, uint8_t alaw_byte)
{
    assert(bound_downlink != NULL);
    uint8_t payload[XIAOTAI_PCMA_UP_BYTES];
    memset(payload, alaw_byte, sizeof payload);
    const xiaotai_media_frame_t frame = {
        .format = XIAOTAI_FRAME_PCMA,
        .data = payload,
        .size = sizeof payload,
        .timestamp_ms = 1234U,
        .key = false,
    };
    return bound_downlink(generation, &frame);
}

static xiaotai_frame_result_t send_frame(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    assert(generation == bound);
    if (frame->format == XIAOTAI_FRAME_PCMA) atomic_fetch_add(&audio_sent, 1U);
    if (frame->format == (native_jpeg ? XIAOTAI_FRAME_MJPEG : XIAOTAI_FRAME_H264)) atomic_fetch_add(&sent, 1U);
    return XIAOTAI_FRAME_OK;
}

void view_assert_inactive(uint64_t generation)
{
    assert(xiaotai_media_take(generation, XIAOTAI_FRAME_VIDEO, send_frame) == XIAOTAI_FRAME_INACTIVE);
}

bool __wrap_cloud_rtc_live_is_owner_thread(void) { return false; }
bool __wrap_cloud_rtc_live_is_connected(uint64_t g) { return g == bound; }
bool __wrap_cloud_rtc_live_is_stopping(uint64_t g) { return g != bound; }
void __wrap_cloud_rtc_live_set_notify(void (*notify)(void)) { (void)notify; }

static void retire_audio(uint64_t g)
{
    assert(g == bound);
}

xiaotai_err_t __wrap_cloud_rtc_live_bind(uint64_t g, const xiaotai_cloud_media_bridge_options *options,
                                  CloudLiveUplink *uplink)
{
    assert(options->audio_stream == 10 && options->video_stream == 11);
    bound = g;
    bound_downlink = options->downlink;
    *uplink = (CloudLiveUplink){.submit = send_frame, .retire_audio = retire_audio};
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

static xiaotai_err_t spk_open(void *p)
{
    (void)p;
    atomic_fetch_add(&spk_opens, 1U);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_close(void *p)
{
    (void)p;
    atomic_fetch_add(&spk_closes, 1U);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_write(void *p, void *data, size_t n)
{
    (void)p;
    const int16_t *pcm = (const int16_t *)data;
    const size_t samples = n / sizeof(int16_t);
    for (size_t i = 0U; i < samples; ++i) {
        if (pcm[i] != 0) {
            atomic_fetch_add(&spk_nonzero_pcm, 1U);
            break;
        }
    }
    atomic_fetch_add(&spk_writes, 1U);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_set_volume(void *p, uint8_t percent)
{
    (void)p;
    atomic_store(&spk_volume, percent);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_set_muted(void *p, bool muted)
{
    (void)p;
    atomic_store(&spk_muted, muted);
    return XIAOTAI_OK;
}
static xiaotai_err_t spk_set_enabled(void *p, bool enabled)
{
    (void)p;
    atomic_store(&spk_enabled, enabled);
    return XIAOTAI_OK;
}
static const xiaotai_audio_output_t *speaker(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t s = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = spk_open,
        .close = spk_close,
        .write = spk_write,
        .set_volume = spk_set_volume,
        .set_muted = spk_set_muted,
        .set_enabled = spk_set_enabled,
    };
    return (!i && atomic_load(&spk_present)) ? &s : NULL;
}

const xiaotai_board_ops_t *__real_xiaotai_board_selected(void);
const xiaotai_board_ops_t *__wrap_xiaotai_board_selected(void)
{
    static xiaotai_board_ops_t board;
    board = *__real_xiaotai_board_selected();
    board.audio_input = mic;
    board.audio_output = speaker;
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
