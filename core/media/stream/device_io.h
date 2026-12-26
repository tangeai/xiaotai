// SPDX-License-Identifier: MIT
#pragma once
#include "../src/pipeline.h"
#include "../sense/local.h"

/* Optional device backend for the same pipeline. No second controller.
 * The owner serializes lifecycle calls. Locked entries must not perform
 * device I/O, wait on a device, allocate memory or call a frame sink. */
bool xt_formats_valid(xiaotai_media_audio_pair_t formats, xiaotai_h264_profile_t profile);
bool xt_formats_symmetric(xiaotai_media_audio_pair_t formats);
xiaotai_media_status_t xt_stream_decoder_open(media_session_t *s);
xiaotai_err_t xt_stream_dispose(media_session_t *s);
xiaotai_media_status_t xt_play_asset(uint32_t id, unsigned volume, bool mute);

/* Takes the common pipeline lock on success, including when *s == NULL. */
xiaotai_media_status_t xt_stream_lock(media_session_t **s);
xiaotai_media_status_t xt_stream_begin(media_session_t *s);
void xt_stream_started(media_session_t *s, xiaotai_media_status_t status);
void xt_stream_gate(media_session_t *s, bool transmit);
void xt_stream_key(media_session_t *s);
void xt_stream_level(media_session_t *s);
void xt_stream_stop_locked(media_session_t *s);
/* Wait for the playback worker to acknowledge a new round, yielding the lock. */
xiaotai_media_status_t xt_stream_flush_locked(media_session_t *s);
void xt_stream_metrics(media_session_t *s);
bool xt_stream_publishing(const media_session_t *s);
bool xt_stream_observing(const media_session_t *s);
void xt_stream_peek(media_session_t *s, xiaotai_frame_kind_t kind);
void xt_stream_retire(media_session_t *s, xiaotai_frame_kind_t kind, xiaotai_frame_result_t result);
xiaotai_frame_result_t xt_stream_submit_locked(media_session_t *s, const xiaotai_media_frame_t *frame, bool audio);
