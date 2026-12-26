// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media_async.h"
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
CHECK_CONST(XIAOTAI_H264_LIVE == 0, "XIAOTAI_H264_LIVE must remain 0");
CHECK_CONST(XIAOTAI_H264_SELF_TEST == 1, "XIAOTAI_H264_SELF_TEST must remain 1");
CHECK_CONST(XIAOTAI_H264_VOIP == 2, "XIAOTAI_H264_VOIP appended at tail");
CHECK_CONST((xiaotai_h264_profile_t)0 == XIAOTAI_H264_LIVE, "zero-init h264 profile must be LIVE");

/* Optional controls. Verify the signatures without creating an unresolved
 * dependency on a provider in the default media target. */
#ifdef __cplusplus
#define ASYNC(name, result, args) static_assert(std::is_same_v<decltype(&xiaotai_media_##name), result (*) args>, #name)
#else
#define ASYNC(name, result, args) _Static_assert(_Generic(&xiaotai_media_##name, result (*) args: 1, default: 0), #name)
#endif
CHECK_CONST(XIAOTAI_MEDIA_ASYNC_IDLE == 0 && XIAOTAI_MEDIA_FIT_CONTAIN == 0, "inactive defaults");
CHECK_CONST(XIAOTAI_MEDIA_CAPTURE_OFF == 0 && XIAOTAI_MEDIA_VISION_OFF == 0, "analysis off");
CHECK_CONST(sizeof(xiaotai_media_listener_status_t) <= 1024, "no clip data in observations");
CHECK_CONST(sizeof(xiaotai_media_vision_status_t) <= 128, "no pixel data in observations");

CHECK(async_init, (void));
ASYNC(async_shutdown, void, (void));
CHECK(start_async, (const xiaotai_media_async_config_t *));
ASYNC(async_phase, xiaotai_media_async_phase_t, (void));
ASYNC(stop_async, void, (uint32_t));
ASYNC(publish, void, (uint32_t, bool, bool));
ASYNC(camera_idle, bool, (uint32_t));
CHECK(set_privacy, (uint32_t, bool, bool));
ASYNC(mark_round, void, (uint32_t, xiaotai_media_round_t));
ASYNC(drained, bool, (uint32_t));

CHECK(view_init, (unsigned, unsigned, unsigned));
ASYNC(view_shutdown, void, (void));
CHECK(view_reset, (int, uint64_t, unsigned, xiaotai_media_fit_t));
ASYNC(view_flush, void, (int, uint64_t));
CHECK(view_copy, (const xiaotai_media_destination_t *, xiaotai_media_picture_t *));

CHECK(listener_init, (void));
CHECK(listener_configure, (const xiaotai_media_listener_config_t *));
ASYNC(listener_read, bool, (uint32_t, xiaotai_media_listener_status_t *));
ASYNC(listener_idle, bool, (void));
ASYNC(listener_shutdown, void, (void));
ASYNC(listener_take, bool, (xiaotai_media_clip_t *));
ASYNC(listener_release, void, (xiaotai_media_clip_t *));
CHECK(listener_speak, (uint32_t, uint8_t *, size_t));
ASYNC(listener_silence, void, (void));

CHECK(vision_init, (void));
CHECK(vision_begin, (uint32_t));
ASYNC(vision_end, void, (uint32_t));
ASYNC(vision_idle, bool, (void));
ASYNC(vision_read, bool, (uint32_t, xiaotai_media_vision_status_t *));
ASYNC(vision_shutdown, void, (void));
