// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media_control.h" /* Standalone, repeatable include. */
#include "xiaotai/media_analysis.h"
#include "xiaotai/media_analysis.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK(name, args) static_assert(std::is_same_v<decltype(&xiaotai_media_##name), xiaotai_media_status_t (*) args>, #name)
#else
#define CHECK(name, args) _Static_assert(_Generic(&xiaotai_media_##name, xiaotai_media_status_t (*) args: 1, default: 0), #name)
#endif
CHECK(prepare, (uint64_t, const xiaotai_media_config_t *));
CHECK(start, (uint64_t));
CHECK(set_capture, (uint64_t, bool));
CHECK(flush_playback, (uint64_t));
CHECK(request_key, (uint64_t));
CHECK(set_output, (unsigned, bool));
CHECK(get_output, (unsigned *, bool *));
CHECK(play_prompt, (uint32_t));
CHECK(stop, (uint64_t, uint32_t));
CHECK(prepare_profile, (uint64_t, const xiaotai_media_config_t *, xiaotai_playback_policy_t,
                        xiaotai_h264_profile_t));
CHECK(prepare_audio_profile, (uint64_t, const xiaotai_media_config_t *, xiaotai_playback_policy_t,
                              xiaotai_h264_profile_t, xiaotai_media_audio_pair_t));
CHECK(mix_start, (uint64_t, uint64_t, uint32_t, uint32_t));
CHECK(mix_cancel, (uint64_t, uint64_t));
CHECK(get_diagnostics, (uint64_t, xiaotai_media_diagnostics_t *));
CHECK(enable_loopback, (uint64_t, bool, bool));
CHECK(finalize_loopback, (uint64_t));

typedef xiaotai_media_status_t (*sample_fn)(void **, const uint8_t *, size_t, unsigned, unsigned,
                                           xiaotai_media_observation_t *);
typedef xiaotai_media_status_t (*retire_fn)(void **);
#ifdef __cplusplus
static_assert(std::is_same_v<decltype(xiaotai_media_image_analyzer.sample), sample_fn>);
static_assert(std::is_same_v<decltype(xiaotai_media_image_analyzer.close), retire_fn>);
#else
_Static_assert(_Generic(xiaotai_media_image_analyzer.sample, sample_fn: 1, default: 0), "sample");
_Static_assert(_Generic(xiaotai_media_image_analyzer.close, retire_fn: 1, default: 0), "close");
#endif

#ifdef __cplusplus
#define CHECK_COUNTER(field) static_assert(std::is_same_v<decltype(xiaotai_media_diagnostics_t::field), uint64_t>, #field)
#else
#define CHECK_COUNTER(field) _Static_assert(_Generic(((xiaotai_media_diagnostics_t *)0)->field, uint64_t: 1, default: 0), #field)
#endif
CHECK_COUNTER(audio_read_errors);
CHECK_COUNTER(capture_overruns);
CHECK_COUNTER(playback_write_errors);

#ifdef __cplusplus
#define CHECK_CONST(expr, msg) static_assert((expr), msg)
#else
#define CHECK_CONST(expr, msg) _Static_assert((expr), msg)
#endif
CHECK_CONST(XIAOTAI_VIDEO_OFF == 0 && XIAOTAI_VIDEO_H264 == 1 &&
            XIAOTAI_VIDEO_MJPEG == 2 && XIAOTAI_VIDEO_H265 == 3, "video modes");
CHECK_CONST(sizeof(((xiaotai_media_video_capabilities_t *)0)->duplex_mask) == 2, "nine pairs");
CHECK_CONST(sizeof(xiaotai_media_video_capabilities_t) == 14 &&
            offsetof(xiaotai_media_video_capabilities_t, duplex_mask) == 2 &&
            offsetof(xiaotai_media_video_capabilities_t, screen_width) == 4 &&
            offsetof(xiaotai_media_video_capabilities_t, up_rotation_deg) == 12, "capture layout");
#ifdef __cplusplus
constexpr bool check_duplex_bits()
{
    constexpr unsigned expected[4][4] = {
        {0, 0, 0, 0},
        {0, 1, 2, 16},
        {0, 4, 8, 32},
        {0, 64, 128, 256},
    };
    for (unsigned up = 0; up < 4; ++up)
        for (unsigned down = 0; down < 4; ++down)
            if (xiaotai_video_duplex_bit(up, down) != expected[up][down])
                return false;
    return true;
}
static_assert(check_duplex_bits());
#endif

CHECK_CONST(XIAOTAI_H264_LIVE == 0, "XIAOTAI_H264_LIVE must remain 0");
CHECK_CONST(XIAOTAI_H264_SELF_TEST == 1, "XIAOTAI_H264_SELF_TEST must remain 1");
CHECK_CONST(XIAOTAI_H264_VOIP == 2, "XIAOTAI_H264_VOIP appended at tail");
CHECK_CONST((xiaotai_h264_profile_t)0 == XIAOTAI_H264_LIVE, "zero-init h264 profile must be LIVE");

/* Re-declare after checking the type: C++ compilers must also diagnose
 * lost C linkage, not silently accept an equivalent C++ function type. */
#ifdef __cplusplus
extern "C" {
#define FIELD(t, m, type) static_assert(std::is_same_v<decltype(t::m), type>, #t "." #m)
#else
#define FIELD(t, m, type) _Static_assert(_Generic(((t *)0)->m, type: 1, default: 0), #t "." #m)
#endif
#define LOCAL_CHECK(name, args) \
    CHECK(name, args); \
    extern xiaotai_media_status_t xiaotai_media_##name args

LOCAL_CHECK(image_model_open, (xiaotai_media_image_model_t **, unsigned, unsigned, unsigned,
                         xiaotai_media_image_grid_t *, unsigned));
LOCAL_CHECK(image_model_run, (xiaotai_media_image_model_t *, const uint8_t *, size_t,
                        unsigned, unsigned, uint8_t, const void **, unsigned, unsigned *));
LOCAL_CHECK(image_model_close, (xiaotai_media_image_model_t **));

LOCAL_CHECK(bind_camera_permit, (uint64_t, uint32_t *));
LOCAL_CHECK(camera_stop_confirmed, (uint64_t));
LOCAL_CHECK(set_inputs, (uint64_t, bool, xiaotai_media_camera_gate_t));
LOCAL_CHECK(playback_progress, (uint64_t, bool, bool *, uint64_t *));
LOCAL_CHECK(load_prompt, (uint32_t, const uint8_t *, size_t));
LOCAL_CHECK(enable_local, (uint64_t, const xiaotai_media_local_options_t *));
LOCAL_CHECK(get_local_status, (uint64_t, xiaotai_media_local_status_t *));
LOCAL_CHECK(take_local_clip, (uint64_t, xiaotai_media_local_clip_t *));
LOCAL_CHECK(return_local_clip, (uint64_t, xiaotai_media_local_clip_t *));
#ifdef __cplusplus
}
#endif
#undef LOCAL_CHECK
FIELD(xiaotai_media_image_grid_t, width, unsigned);
FIELD(xiaotai_media_image_grid_t, height, unsigned);
FIELD(xiaotai_media_image_grid_t, channels, unsigned);
FIELD(xiaotai_media_image_grid_t, row_bytes, unsigned);
FIELD(xiaotai_media_image_grid_t, bytes, uint32_t);
FIELD(xiaotai_media_image_grid_t, zero_point, int32_t);
FIELD(xiaotai_media_image_grid_t, scale, float);
FIELD(xiaotai_media_local_options_t, version, uint16_t);
FIELD(xiaotai_media_local_options_t, bytes, uint16_t);
FIELD(xiaotai_media_local_options_t, flags, uint32_t);
FIELD(xiaotai_media_local_status_t, generation, uint64_t);
FIELD(xiaotai_media_local_status_t, sequence, uint64_t);
FIELD(xiaotai_media_local_clip_t, samples, uint32_t);
FIELD(xiaotai_media_local_clip_t, generation, uint64_t);
FIELD(xiaotai_media_local_clip_t, ticket, uint64_t);
FIELD(xiaotai_media_local_clip_t, sequence, uint64_t);
FIELD(xiaotai_media_local_clip_t, first_sample, uint64_t);
FIELD(xiaotai_media_local_clip_t, pcm, const int16_t *);
FIELD(xiaotai_media_local_options_t, max_samples, uint32_t);
FIELD(xiaotai_media_local_options_t, holdoff_ms, uint32_t);
FIELD(xiaotai_media_local_options_t, threshold_ppm, uint32_t);
FIELD(xiaotai_media_local_status_t, version, uint16_t);
FIELD(xiaotai_media_local_status_t, bytes, uint16_t);
FIELD(xiaotai_media_local_status_t, flags, uint32_t);
FIELD(xiaotai_media_local_status_t, score_ppm, uint32_t);
FIELD(xiaotai_media_local_status_t, ready_clips, uint32_t);
FIELD(xiaotai_media_local_status_t, remaining_ms, uint32_t);
FIELD(xiaotai_media_local_status_t, recording, uint32_t);
FIELD(xiaotai_media_local_status_t, samples, uint64_t);
FIELD(xiaotai_media_local_status_t, gaps, uint64_t);
FIELD(xiaotai_media_local_status_t, dropped_samples, uint64_t);
FIELD(xiaotai_media_local_status_t, scores, uint64_t);
FIELD(xiaotai_media_local_status_t, detections, uint64_t);
FIELD(xiaotai_media_local_clip_t, version, uint16_t);
FIELD(xiaotai_media_local_clip_t, bytes, uint16_t);
FIELD(xiaotai_media_observation_t, generation, uint64_t);
FIELD(xiaotai_media_observation_t, sequence, uint64_t);
FIELD(xiaotai_media_observation_t, sampled_ms, uint64_t);
FIELD(xiaotai_media_observation_t, version, uint16_t);
FIELD(xiaotai_media_observation_t, bytes, uint16_t);
FIELD(xiaotai_media_observation_t, flags, uint32_t);
FIELD(xiaotai_media_observation_t, count, uint32_t);
CHECK_CONST(XIAOTAI_MEDIA_OBSERVATION_VERSION == 1U && sizeof(xiaotai_media_region_t) == 20U &&
            offsetof(xiaotai_media_observation_t, regions) == 48U &&
            sizeof(xiaotai_media_observation_t) == 288U, "copied observation v1");
#undef FIELD
CHECK_CONST(XIAOTAI_MEDIA_LOCAL_VERSION == 1U, "local capture version");
CHECK_CONST(XIAOTAI_MEDIA_LOCAL_CLIPS == 1U, "clip bit");
CHECK_CONST(XIAOTAI_MEDIA_LOCAL_SCORES == 2U, "score bit");
CHECK_CONST(sizeof(xiaotai_media_local_options_t) == 20U, "fixed v1 options");
CHECK_CONST(sizeof(xiaotai_media_local_status_t) == 80U, "fixed v1 snapshot");
CHECK_CONST(sizeof(xiaotai_media_local_clip_t) <= 48U, "zero-copy descriptor");
CHECK_CONST(XIAOTAI_MEDIA_CLIP_MIN_SAMPLES == 32000U && XIAOTAI_MEDIA_CLIP_MAX_SAMPLES == 960000U,
            "capture range");
CHECK_CONST(XIAOTAI_MEDIA_HOLDOFF_MAX_MS == 86400000U && XIAOTAI_MEDIA_SCORE_MAX_PPM == 1000000U,
            "capture units");
CHECK_CONST(XIAOTAI_H264_HD_WIDE == 16 && XIAOTAI_H264_HD_STANDARD == 17 &&
            XIAOTAI_H264_HD_PORTRAIT == 18, "explicit optional native profiles");
CHECK_CONST(XIAOTAI_MEDIA_CAMERA_OFF == 0 && XIAOTAI_MEDIA_CAMERA_LIVE == 1 &&
            XIAOTAI_MEDIA_CAMERA_BLACK == 2 && XIAOTAI_MEDIA_CAMERA_OBSERVE == 3, "camera gates");
CHECK_CONST(XIAOTAI_MEDIA_PROMPT_MIN_HZ == 8000U && XIAOTAI_MEDIA_PROMPT_MAX_HZ == 48000U,
            "prompt sample rates");
CHECK_CONST(XIAOTAI_MEDIA_PROMPT_MAX_BYTES == 2097152U, "whole prompt file limit");
