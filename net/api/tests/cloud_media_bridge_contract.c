// SPDX-License-Identifier: MIT
#include <stddef.h>
#include "xiaotai/cloud_media_bridge.h"
#include "xiaotai/rtc_backend.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK static_assert
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#else
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

typedef xiaotai_cloud_media_bridge_options Options;
typedef xiaotai_err_t (*Bind)(xiaotai_cloud_service_session *, uint64_t, const Options *,
                              xiaotai_frame_sink_t *);
typedef xiaotai_err_t (*BindAudio)(xiaotai_cloud_service_session *, uint64_t, const Options *,
                                   xiaotai_media_audio_pair_t, xiaotai_frame_sink_t *);
typedef xiaotai_err_t (*QueryAudio)(xiaotai_cloud_service_session *, uint64_t, xiaotai_media_audio_pair_t *);
typedef xiaotai_frame_result_t (*Take)(uint64_t, xiaotai_frame_kind_t, xiaotai_frame_sink_t);

CHECK_TYPE(&xiaotai_cloud_media_bridge_bind, Bind);
CHECK_TYPE(&xiaotai_cloud_media_bridge_bind_audio_profile, BindAudio);
CHECK_TYPE(&xiaotai_cloud_media_bridge_query_audio_profile, QueryAudio);
CHECK_TYPE(((Options *)0)->downlink, xiaotai_frame_sink_t);
CHECK_TYPE(&xiaotai_media_submit, xiaotai_frame_sink_t);
CHECK_TYPE(&xiaotai_media_take, Take);
CHECK_TYPE(((xiaotai_rtc_frame_t *)0)->codec, uint8_t);
CHECK_TYPE(((xiaotai_rtc_caps_t *)0)->alaw_16k_up_opus_16k_down, bool);
CHECK_TYPE(((xiaotai_rtc_caps_t *)0)->opus_16k_duplex, bool);
CHECK(offsetof(xiaotai_rtc_caps_t, opus_16k_duplex) >
      offsetof(xiaotai_rtc_caps_t, alaw_16k_up_opus_16k_down), "append-only capability");
CHECK(XIAOTAI_RTC_AUDIO_PCMA_8K == 0, "legacy audio uses codec zero");
CHECK(XIAOTAI_RTC_VIDEO_NONE == 0 && XIAOTAI_RTC_VIDEO_H264 == 1 && XIAOTAI_RTC_VIDEO_MJPEG == 2,
      "legacy video codecs");
CHECK(XIAOTAI_RTC_VIDEO_H265 == 5, "H265 follows the audio tags");
CHECK(XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H265) == (1u << 5), "H265 capability bit");
CHECK(XIAOTAI_RTC_AUDIO_ALAW_16K == 3 && XIAOTAI_RTC_AUDIO_OPUS_16K == 4,
      "directional audio must not alias a legacy video codec");
CHECK_TYPE(((xiaotai_media_audio_pair_t *)0)->up, xiaotai_audio_uplink_t);
CHECK_TYPE(((xiaotai_media_audio_pair_t *)0)->down, xiaotai_audio_downlink_t);
CHECK(XIAOTAI_AUDIO_UP_PCMA_8K == 0 && XIAOTAI_AUDIO_DOWN_PCMA_8K == 0,
      "cleared output is the legacy zero pair, not a successful query");
CHECK(XIAOTAI_AUDIO_UP_OPUS_16K != XIAOTAI_AUDIO_UP_ALAW_16K &&
      XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET != XIAOTAI_AUDIO_DOWN_OPUS_16K,
      "packet Opus must not select the fixed A-law/Opus pair");
