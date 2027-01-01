// SPDX-License-Identifier: MIT
#include "xiaotai/media_frame.h"

#ifdef __cplusplus
#include <type_traits>
#define CHECK static_assert
#define CHECK_TYPE(expr, type) static_assert(std::is_same_v<decltype(expr), type>, #expr)
#else
#define CHECK _Static_assert
#define CHECK_TYPE(expr, type) _Static_assert(_Generic((expr), type: 1, default: 0), #expr)
#endif

CHECK(XIAOTAI_FRAME_H265 == 5, "H.265 appended");
typedef xiaotai_frame_result_t (*sink_t)(uint64_t, const xiaotai_media_frame_t *);
typedef xiaotai_frame_result_t (*take_t)(uint64_t, xiaotai_frame_kind_t, sink_t);
CHECK_TYPE(&xiaotai_media_take, take_t);
CHECK_TYPE(&xiaotai_media_submit, sink_t);
CHECK_TYPE(((xiaotai_media_frame_t *)0)->data, const uint8_t *);
CHECK_TYPE(((xiaotai_media_audio_pair_t *)0)->up, xiaotai_audio_uplink_t);
CHECK_TYPE(((xiaotai_media_audio_pair_t *)0)->down, xiaotai_audio_downlink_t);
CHECK(XIAOTAI_AUDIO_UP_PCMA_8K == 0 && XIAOTAI_AUDIO_DOWN_PCMA_8K == 0, "zero selects PCMA");
CHECK(XIAOTAI_AUDIO_UP_ALAW_16K == 1 && XIAOTAI_AUDIO_DOWN_OPUS_16K == 1, "fixed wideband pair");
CHECK(XIAOTAI_AUDIO_UP_OPUS_16K == 2 && XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET == 2, "packet Opus selections");
CHECK(XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS == 3, "tagged reception requires explicit selection");
CHECK(XIAOTAI_FRAME_PCMA == 0 && XIAOTAI_FRAME_H264 == 1 && XIAOTAI_FRAME_MJPEG == 2, "legacy tags");
CHECK(XIAOTAI_FRAME_ALAW_16K == 3 && XIAOTAI_FRAME_OPUS_16K == 4, "distinct audio tags");
CHECK(XIAOTAI_PCMA_RATE_HZ == 8000 && XIAOTAI_PCMA_UP_BYTES == 160 && XIAOTAI_PCMA_DOWN_MAX == 320, "PCMA");
CHECK(XIAOTAI_ALAW_16K_UP_BYTES == 320 && XIAOTAI_OPUS_16K_DOWN_SAMPLES == 320, "20 ms at 16 kHz");
CHECK(XIAOTAI_OPUS_16K_DUPLEX_UP_SAMPLES == 320, "20 ms mono uplink");
CHECK(XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES == 1920, "120 ms ceiling for opt-in packet mode");
CHECK(XIAOTAI_OPUS_16K_PACKET_MAX_SAMPLES > XIAOTAI_OPUS_16K_DOWN_SAMPLES,
      "the fixed 20 ms pair keeps its own bound");

/* Packet input is distinct from the bounded frame delivered to the queue. */
typedef xiaotai_frame_result_t (*pcma_sink_t)(void *, const xiaotai_media_frame_t *);
typedef xiaotai_frame_result_t (*pcma_split_t)(const uint8_t *, size_t, uint32_t, pcma_sink_t, void *);
CHECK_TYPE((xiaotai_pcma_slice_sink_t)0, pcma_sink_t);
CHECK_TYPE(&xiaotai_media_split_pcma_downlink, pcma_split_t);
CHECK(XIAOTAI_PCMA_DOWN_PACKET_MAX == 8192U, "accept bounded browser packets");
CHECK((XIAOTAI_PCMA_DOWN_PACKET_MAX + XIAOTAI_PCMA_DOWN_MAX - 1U) / XIAOTAI_PCMA_DOWN_MAX == 26U,
      "bounded callback fan-out");
