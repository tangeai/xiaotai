// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/media_audio_format.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ② -> ④b. One device pipeline owned by the assembly for its lifetime.
 * One control task serializes synchronous calls outside interrupts and frame
 * callbacks. No business callbacks. Runtime faults and levels use events
 * tagged with the generation. No pointer survives a control call. */
typedef enum {
    XIAOTAI_MEDIA_OK = 0,
    XIAOTAI_MEDIA_INVALID,     /* null, out of range or inconsistent configuration */
    XIAOTAI_MEDIA_STATE,       /* wrong phase or stale generation */
    XIAOTAI_MEDIA_BUSY,        /* resource occupied, retry later */
    XIAOTAI_MEDIA_UNSUPPORTED, /* missing capability or prompt */
    XIAOTAI_MEDIA_NO_MEMORY,
    XIAOTAI_MEDIA_IO,          /* device or codec failure */
    XIAOTAI_MEDIA_TIMEOUT      /* stop discarded pending playback */
} xiaotai_media_status_t;

typedef enum {
    XIAOTAI_VIDEO_OFF = 0,
    XIAOTAI_VIDEO_H264,
    XIAOTAI_VIDEO_MJPEG
} xiaotai_video_mode_t;

/* Read-only query on the serial media control task (owner thread). No
 * generation required. Never open, reserve or alter the camera or encoder.
 * Match registered camera callbacks and capabilities against the HAL video
 * encoder query for pixel format, dimensions, row alignment and color space.
 * Prefer XIAOTAI_VIDEO_H264 (e.g. YUV420_PAIRED with hardware H.264), then
 * XIAOTAI_VIDEO_MJPEG for native JPEG or YUV422 with software or hardware
 * JPEG encoding (e.g. 320x240 YUV422 with software JPEG). Return
 * XIAOTAI_VIDEO_OFF if no camera is registered or no compatible format
 * and encoding path can be confirmed. Current capabilities alone do not
 * guarantee prepare or start success. Both must report runtime I/O errors,
 * memory shortages and resource conflicts as usual. */
xiaotai_video_mode_t xiaotai_media_get_preferred_video_mode(void);

/* up_mask and down_mask use bit (1u << mode) for each non-OFF encoder
 * and decoder/display path. duplex_mask bit (2 * (up - 1) + down - 1)
 * denotes an actually concurrent pair (H264=1, MJPEG=2). Never infer
 * sendrecv from independent paths. Caller sendonly needs an encoder
 * and a receive-only callee with the matching decoder. */
typedef struct {
    uint8_t up_mask, down_mask, duplex_mask;
    uint16_t screen_width, screen_height; /* logical pixels, both zero if absent */
    /* Actual uplink camera capture size in pixels before rotation.
     * Zero if the camera is absent or the dimension is unknown. */
    uint16_t up_width;
    uint16_t up_height;
    /* Normalized camera rotation: 0, 90, 180 or 270 degrees.
     * Treat unspecified or other values as 0. */
    uint16_t up_rotation_deg;
} xiaotai_media_video_capabilities_t;

/* Serial read on the media control task (owner), without a generation.
 * Never open, reserve or alter hardware. Apply the same uplink checks and
 * preference as xiaotai_media_get_preferred_video_mode(). NULL: INVALID. */
xiaotai_media_status_t xiaotai_media_get_video_capabilities(
    xiaotai_media_video_capabilities_t *out);

typedef struct {
    bool capture;         /* reserve microphone, initially gated by transmit */
    bool transmit;        /* requires capture */
    bool decode_audio;    /* accept incoming audio */
    bool playback;        /* requires decode_audio, false for silent checks */
    xiaotai_video_mode_t video; /* camera uplink, also permits diagnostic loopback */
    uint8_t down_video; /* decoder, xiaotai_video_mode_t, zero = XIAOTAI_VIDEO_OFF */
} xiaotai_media_config_t;

/* Idle -> prepared. Caller supplies a strictly increasing nonzero generation
 * per attempt, shared with the frame endpoint. Require capture, decode_audio
 * or either video direction. Copy config, reserve resources and warm codecs without publishing
 * frames. Failure releases partial acquisition. All subsequent stream calls
 * require the active generation. Errors preserve phase except as noted below. */
xiaotai_media_status_t xiaotai_media_prepare(uint64_t generation, const xiaotai_media_config_t *config);

typedef enum {
    XIAOTAI_PLAYBACK_DEFAULT = 0, /* existing playback behavior */
    XIAOTAI_PLAYBACK_CONTINUOUS,  /* prime once, fill underruns with silence */
    XIAOTAI_PLAYBACK_BURST        /* buffer bursts, play without initial priming */
} xiaotai_playback_policy_t;

typedef enum {
    XIAOTAI_H264_LIVE = 0,  /* 800000 bits/s */
    XIAOTAI_H264_SELF_TEST, /* 2000000 bits/s */
    XIAOTAI_H264_VOIP       /* VoIP 320x240@15fps, 200000 bits/s */
} xiaotai_h264_profile_t;

/* Same lifecycle and rollback as prepare. The original prepare selects
 * DEFAULT and LIVE. Choices apply only to this generation. Continuous
 * playback primes for 320 ms of audio or 320 ms from the first block,
 * whichever comes first. Burst playback accommodates 20 s of queued audio on
 * boards with external RAM and at least 400 ms on boards without.
 * Unknown values, non-default policy without playback or non-default H.264
 * profile without H.264 return INVALID. Missing capability returns UNSUPPORTED
 * and buffer allocation failure returns NO_MEMORY. Never substitute another
 * profile. */
xiaotai_media_status_t xiaotai_media_prepare_profile(uint64_t generation, const xiaotai_media_config_t *config,
                                                     xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile);

/* Same generation, policy, rollback and video rules as prepare_profile.
 * Both older prepare calls select PCMA/PCMA. Copy formats for this attempt.
 * Only the pairs in media_audio_format.h are valid. Reject unknown values,
 * other combinations and non-default pairs without an audio path with
 * INVALID. Only enabled directions need codecs. UP_OPUS_16K requires 20 ms
 * encoding; DOWN_OPUS_16K_PACKET requires decoding a whole packet up to
 * 120 ms. Neither is implied by fixed 20 ms DOWN_OPUS_16K support. Return
 * UNSUPPORTED for a missing capability. Never fall back or infer by size. */
xiaotai_media_status_t xiaotai_media_prepare_audio_profile(
    uint64_t generation, const xiaotai_media_config_t *config,
    xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile,
    xiaotai_media_audio_pair_t formats);

typedef enum {
    XIAOTAI_LOOPBACK_UNTESTED = 0,
    XIAOTAI_LOOPBACK_PASS,
    XIAOTAI_LOOPBACK_FAIL
} xiaotai_loopback_result_t;

typedef struct {
    uint64_t generation;
    /* Cumulative mono sample counts and RMS in signed PCM16 amplitude
     * units (0..32768, rounded down), before encoding and after decoding
     * before volume, including silent checks. Zero samples means unmeasured
     * and the corresponding RMS is zero. */
    uint64_t input_samples, decoded_samples;
    uint16_t input_rms, decoded_rms;
    /* Whole frames lost inside enabled paths since start, both directions.
     * Count each discard once, excluding gating and rejected submissions.
     * Zero means no observed loss, including on disabled paths. */
    uint64_t audio_drops, video_drops;
    /* Raw camera frames acquired and latest raw frame before encoding.
     * Dimensions in pixels, size including padding, acquisition wait in us.
     * Zero frames means no measurement and all raw fields are zero.
     * raw_invalid counts checks only when raw_checked is nonzero. */
    uint64_t raw_frames;
    uint64_t raw_checked, raw_invalid; /* empty or constant-byte frames */
    uint16_t raw_width, raw_height;
    uint32_t raw_bytes, raw_wait_us;
    uint32_t encode_us; /* last successful encode, zero if unavailable */
    /* Diagnostic checks only. Untested until the first check completes.
     * Compare encoded bytes in order and video key flags. Each video
     * round trip must finish with exactly one matching return. Missing
     * (including the last frame), extra or mismatched returns fail that
     * check immediately, without waiting for another send. Pass if all
     * completed checks match. Failure sticks until stop. */
    xiaotai_loopback_result_t audio_loopback, video_loopback;

    /* Independent of frame drops and fault events. Reset at each successful
     * start. Retries, replacement frames and capture gating never erase
     * errors. Count calls directly, never again via device error totals. */
    uint64_t audio_read_errors; /* one per failed input read (including timeout)
                                 * or byte count != requested, once if both */
    /* Input blocks lost, not samples or read calls. Accumulate successive
     * unsigned 32-bit deltas of the device overrun count, once per block.
     * Baseline after settling each time capture opens, exclude closed
     * intervals and preserve accumulated deltas across reopen. */
    uint64_t capture_overruns;
    uint64_t playback_write_errors; /* one per failed output write call,
                                     * including each failed sub-block write */
} xiaotai_media_diagnostics_t;

/* Read one coherent snapshot of the running generation into caller storage.
 * Reset on successful start, invalidate on stop. No reset on read or capture
 * gating. Counters saturate. Null out or zero generation returns INVALID,
 * otherwise idle, prepared, stopping or mismatched generation returns STATE.
 * Only OK writes out. No frame data or ownership crosses this interface. */
xiaotai_media_status_t xiaotai_media_get_diagnostics(uint64_t generation, xiaotai_media_diagnostics_t *out);

/* Prepared -> running. Reset filters, open selected paths and enable frame
 * exchange. Failure rolls back to prepared. Device audio is mono signed
 * 16-bit PCM at 16000 Hz after channel selection, 320 samples per block. */
xiaotai_media_status_t xiaotai_media_start(uint64_t generation);

/* Running with capture. Gate publication only. Closing discards pending
 * microphone frames and waits for the active audio sink to return. Reopening
 * begins with fresh samples. Repeating the current setting succeeds. */
xiaotai_media_status_t xiaotai_media_set_capture(uint64_t generation, bool transmit);

/* Running with playback. Drop downlink audio accepted before this call and not
 * yet handed to the output, e.g. when the platform interrupts an answer: queued
 * frames, the rest of the block being written and decoder history. On OK none
 * of it may enter the output. Samples the device already holds may drain.
 * A concurrent submission falls entirely before or after the call. Audio
 * accepted afterwards plays as it does after start, CONTINUOUS primes again.
 *
 * The session keeps running. Do not change capture, uplink, video, output
 * settings or a local prompt, and do not wait for the queue to play out.
 * These drops are requested, so audio_drops does not count them. An empty
 * queue succeeds. A zero generation returns INVALID. Any other phase, a
 * mismatched generation or a session without playback returns STATE. */
xiaotai_media_status_t xiaotai_media_flush_playback(uint64_t generation);

/* Running with H.264. Coalesce requests for the next encoded key frame. */
xiaotai_media_status_t xiaotai_media_request_key(uint64_t generation);

/* Device settings in any phase. Assembly supplies initial level and mute.
 * Clamp to 100 percent. Mute forces zero output but preserves the level.
 * Apply on the output owner before the next block. Read both stored values
 * into distinct non-null outputs on success only. */
xiaotai_media_status_t xiaotai_media_set_output(unsigned percent, bool muted);
xiaotai_media_status_t xiaotai_media_get_output(unsigned *percent, bool *muted);

/* Idle only. Play one nonzero local asset ID to completion under the same
 * output settings, releasing the output before return. No mixing. */
xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t asset_id);

/* Running with playback. Schedule one repeating local prompt without waiting
 * for it to finish. gap_ms is the silence between repetitions (zero: none).
 * Mix even during downlink gaps. While rendering a prompt, add half of each
 * source before volume and mute. Use actual speaker output for echo reference.
 * Do not acquire capture, change output settings or replace queued downlink.
 *
 * Use a nonzero prompt generation increasing within the session. Zero IDs
 * return INVALID. A stale session, retired prompt or wrong phase returns
 * STATE. Repeating the live request is a successful no-op, changing its
 * parameters returns INVALID. A newer prompt while one is live returns BUSY.
 * Missing asset or mixing capability returns UNSUPPORTED. Failure leaves
 * the current mix unchanged and does not advance the prompt generation. */
xiaotai_media_status_t xiaotai_media_mix_start(uint64_t generation, uint64_t prompt_generation,
                                               uint32_t asset_id, uint32_t gap_ms);

/* Cancel only this session/prompt pair. Zero IDs or a future prompt ID
 * return INVALID (before the first start all prompt IDs are future IDs).
 * Wrong session or phase returns STATE. Older or already canceled IDs
 * succeed without affecting a newer prompt.
 * On OK no more samples or repetitions of the canceled prompt may enter
 * the output. Already submitted device samples may drain. Keep unrelated
 * playback running, including any audio queued during the prompt. */
xiaotai_media_status_t xiaotai_media_mix_cancel(uint64_t generation, uint64_t prompt_generation);

/* Prepared/running -> stopping -> idle. Retire any prompt and its repeats
 * before draining playback. Fence new exchanges, stop sources,
 * join in-flight exchanges, discard uplink, then drain accepted playback for
 * at most drain_ms (zero means immediate discard without timeout). This budget
 * excludes joins and device teardown. Drop any remainder, release resources
 * and invalidate generation before return, even on TIMEOUT or IO (IO wins).
 * A repeat for the last stopped generation while idle succeeds. */
xiaotai_media_status_t xiaotai_media_stop(uint64_t generation, uint32_t drain_ms);

/* 仅在 prepared 阶段为当前代次启用诊断回环。代次为零或两个通道均未选时
 * 返回 INVALID。阶段不符（包括已启动）或代次不匹配时返回 STATE。
 * 音频要求 capture、transmit 和 decode_audio 均为 true，视频要求 video
 * 为 H.264 或 MJPEG。所选通道不满足条件时返回 INVALID。
 * 上下行编码不对称时音频回环返回 UNSUPPORTED，不得将上行帧改标为下行帧。
 * 音视频可单独或同时启用。未启用的通道在普通直播中无回环开销，结果
 * 保持 UNTESTED。stop 清除本代次的回环设置和结果。 */
xiaotai_media_status_t xiaotai_media_enable_loopback(uint64_t generation, bool audio, bool video);

/* 调用方确定本次会话的回环等待窗口。窗口截止后，控制任务在查询诊断
 * 和 stop 之前调用本接口，非阻塞地结算已启用的各通道。sink 不得阻塞
 * 或重入，get_diagnostics 只读。代次为零返回 INVALID，非 running 阶段、
 * 代次不匹配或未启用任何回环通道时返回 STATE。
 * 每个已取出的帧（take）须按顺序恰好收到一次匹配返回（submit），
 * 比较编码字节及视频关键帧标志。结算时仍缺返回（包括末帧）立即判 FAIL。
 * 已有 FAIL 保持至 stop。否则，全部匹配且至少一帧为 PASS，未取出帧
 * 为 UNTESTED。结算后至 stop，任何多余的 submit 都立即将对应已启用
 * 通道的结果锁存为 FAIL。 */
xiaotai_media_status_t xiaotai_media_finalize_loopback(uint64_t generation);

#ifdef __cplusplus
}
#endif
