// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/media_audio_format.h"
#include "xiaotai/media_observation.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ② -> ④b. One device pipeline owned by the assembly for its lifetime.
 * One control task serializes synchronous calls outside interrupts and frame
 * callbacks. No business callbacks. Runtime faults and levels use events
 * tagged with the generation. Only an explicitly borrowed local clip or
 * camera permit may outlive a control call. */
typedef enum {
    XIAOTAI_VIDEO_OFF = 0,
    XIAOTAI_VIDEO_H264,
    XIAOTAI_VIDEO_MJPEG,
    XIAOTAI_VIDEO_H265 = 3
} xiaotai_video_mode_t;

/* Each new mode extends the previous square with a column then a row.
 * Bits 0..3 retain H264/MJPEG order. Bits 4..5 receive H265, 6..8 send it.
 * Accept raw mode numbers so callers can reject invalid values without
 * converting them to an enum. OFF and unknown modes return zero. */
#ifdef __cplusplus
constexpr
#endif
static inline uint16_t xiaotai_video_duplex_bit(unsigned up, unsigned down)
{
    const unsigned u = up - 1U;
    const unsigned d = down - 1U;
    if (u >= XIAOTAI_VIDEO_H265 || d >= XIAOTAI_VIDEO_H265)
        return 0;
    const unsigned bit = u < d ? d * d + u : u * u + u + d;
    return (uint16_t)(1U << bit);
}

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
 * and decoder/display path. duplex_mask uses xiaotai_video_duplex_bit
 * for each actually concurrent pair (H264=1, MJPEG=2, H265=3). Never infer
 * sendrecv from independent paths. Caller sendonly needs an encoder
 * and a receive-only callee with the matching decoder. */
typedef struct {
    uint8_t up_mask, down_mask;
    uint16_t duplex_mask;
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
    XIAOTAI_H264_VOIP,      /* VoIP 320x240@15fps, 200000 bits/s */
    /* Optional native H.264 profiles. Explicit selection only. Same
     * generation, no silent substitution for LIVE, SELF_TEST or VOIP.
     * Values 3..15 stay invalid for existing profile-range checks.
     * Each is 15 fps CBR at 1500000 bits/s. Dimensions describe encoded
     * output. A provider must know the selected orientation in advance. */
    XIAOTAI_H264_HD_WIDE = 16,  /* 1280 x 720 */
    XIAOTAI_H264_HD_STANDARD,   /* 960 x 720 */
    XIAOTAI_H264_HD_PORTRAIT    /* 720 x 960, rotated 4:3 capture */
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
 * UNSUPPORTED for a missing capability. Never fall back or infer by size.
 * DOWN_TAGGED_PCMA_OR_OPUS requires both PCMA and packet Opus decoding.
 * Validate each tagged frame by the same size, channel and duration rules
 * as its single-format mode. Reset decoder history at a format boundary,
 * without resetting the generation, timestamps or playout order. */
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

/* Control task, once per prepared camera generation before start.
 * Borrow a distinct naturally aligned uint32_t until media stop confirmation.
 * Only sequentially consistent atomic access: pending 0, open 1, revoked 2
 * (terminal). Zero generation, null or misaligned pointer: INVALID. Wrong
 * generation, phase, duplicate bind or nonpending word: STATE. No bounded
 * atomic access or autonomous shutdown: UNSUPPORTED. Only OK retains it.
 * A bound permit must be open at start, each open/reopen, capture and
 * buffered handoff. A start or reopen with a non-open bound permit
 * returns XIAOTAI_MEDIA_STATE without starting the camera.
 * On revoke fence admission immediately and independently stop the source,
 * discard queued frames and retire outstanding loans even if events fail.
 * See docs/development/voip-camera-contract.md for ownership and ordering. */
xiaotai_media_status_t xiaotai_media_bind_camera_permit(uint64_t generation, uint32_t *permit);

/* Nonblocking control-task poll for the bound generation. INVALID for zero,
 * STATE for unknown, BUSY while pending, IO if shutdown cannot be proven.
 * OK only after stop, sensor and DMA quiescence, queue discard, loan and
 * callback drain and release of the media pipeline's permit reference.
 * Retain OK until next bind. Repeated stop alone cannot prove quiescence. */
xiaotai_media_status_t xiaotai_media_camera_stop_confirmed(uint64_t generation);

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
 * Clamp to 100 percent. Mute preserves the level and forces zero output
 * except for an explicit idle prompt floor (see prompt_start).
 * Apply on the output owner before the next block. Read both stored values
 * into distinct non-null outputs on success only. */
xiaotai_media_status_t xiaotai_media_set_output(unsigned percent, bool muted);
xiaotai_media_status_t xiaotai_media_get_output(unsigned *percent, bool *muted);

/* Idle only. Play one nonzero local asset ID to completion under the same
 * output settings, releasing the output before return. No mixing. */
xiaotai_media_status_t xiaotai_media_play_prompt(uint32_t asset_id);

/* Reserve the top 256 asset IDs for immutable built-ins across all prompt
 * paths. Dynamic assets use 1..BUILTIN_MIN-1. */
#define XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN 0xffffff00U
#define XIAOTAI_MEDIA_PROMPT_RINGBACK    0xffffff00U /* outgoing */
#define XIAOTAI_MEDIA_PROMPT_RINGTONE    0xffffff01U /* incoming */

typedef struct {
    uint32_t repeat_count; /* total plays: 0 forever, 1 once, N exactly N */
    uint32_t gap_ms;       /* silence between plays only, 0 for no gap */
    uint8_t min_volume_pct; /* 0 follows global settings, 1..100 for screenless guidance only */
} xiaotai_media_prompt_options_t;

/* [owner] See xiaotai/framework.h. Serialize prompt_start and prompt_cancel
 * with media control, never from interrupts or frame callbacks. Reentry
 * returns BUSY, zero IDs return INVALID.
 *
 * Idle only (otherwise STATE). Schedule local output without waiting for
 * playback to finish, creating a session or acquiring capture. Copy options
 * before returning. NULL equals all fields zero. Compare requests by field
 * values, ignoring padding and pointer identity. A finite prompt completes
 * naturally after its last play without a trailing gap. While live,
 * prepare variants, play_prompt and load_prompt (including erase) return BUSY.
 *
 * Before each block use max(muted ? 0 : percent, min_volume_pct). An
 * effective level of zero requires all-zero PCM. A nonzero floor overrides
 * mute for this prompt alone. Values above 100 return INVALID. Never change
 * global or persisted settings. Restore the latest global settings before
 * any other output, including after cancellation or failure.
 *
 * Use strictly increasing prompt generations over the pipeline lifetime,
 * independent of session and mix generations. An identical live request
 * returns OK without restarting, changed arguments at that generation
 * return INVALID, an older or retired generation returns STATE and a newer
 * request while live returns BUSY. Missing asset or capability returns
 * UNSUPPORTED, allocation failure NO_MEMORY, output setup failure IO and
 * a previous output still closing BUSY. Failed starts preserve all prior
 * state including the generation counter.
 *
 * On natural completion or asynchronous output I/O failure, stop submitting
 * samples, retire the generation and release the asset borrow and output
 * reservation. Neither prepare nor load_prompt may remain BUSY on account
 * of a retired prompt. Never post a session media.fault event with an
 * idle prompt generation, which can coincide with a session generation. */
xiaotai_media_status_t xiaotai_media_prompt_start(uint64_t prompt_generation, uint32_t asset_id,
                                                 const xiaotai_media_prompt_options_t *options);

/* [owner] Zero or future generation (including before first success)
 * returns INVALID. Older or retired generations return OK in any phase
 * without disturbing a newer prompt or session.
 *
 * For a live prompt, never wait for remaining playback, repetitions or
 * queue drain. Wait only for submission of at most one in-flight PCM block
 * (320 samples at 16 kHz, 20 ms) to finish. Only that block may drain.
 * Return IO on output disable or close failure, BUSY for deferred close
 * (IO takes precedence), otherwise OK. In all three cases retire the
 * generation and release the asset borrow and output reservation before
 * return. No further prompt samples may be submitted. Erase via
 * load_prompt(0,NULL,0) is immediately safe. On OK prepare can follow
 * immediately. A deferred device close may still delay output reuse. */
xiaotai_media_status_t xiaotai_media_prompt_cancel(uint64_t prompt_generation);

/* Running with playback. Schedule one repeating local prompt without waiting
 * for it to finish. gap_ms is the silence between repetitions (zero: none).
 * Here UINT32_MAX remains a gap in milliseconds.
 * Mix even during downlink gaps. While rendering a prompt, add half of each
 * source before volume and mute. Feed the actual mixed speaker output to
 * AEC. Mute or zero volume forces both output and reference PCM to zero.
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

/* Cancel only this session/prompt pair. As for prompt_cancel, wait only
 * for submission of at most one in-flight PCM block, never for remaining
 * playback, repetitions or queue drain. Zero IDs or a future prompt ID
 * return INVALID (before the first start all prompt IDs are future IDs).
 * Wrong session or phase returns STATE. Older or already canceled IDs
 * succeed without affecting a newer prompt.
 * On OK no more samples or repetitions of the canceled prompt may enter
 * the output. At most one already submitted mixed PCM block (320 samples,
 * 20 ms) may drain. Restore unattenuated downlink on the next block,
 * preserving playback order and any audio queued during the prompt. */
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

/* Optional local capture on the same prepared pipeline. No additional
 * pipeline, device owner, transport or callback. Only assemblies providing
 * this capability link these four calls; existing assemblies need no stubs.
 * As for prepare/start/stop, one control task serializes all calls. Never
 * call from an ISR or frame callback. No active polling on the audio task.
 *
 * Set options.version to LOCAL_VERSION and options.bytes to sizeof(*options).
 * Zero unused fields, including results from disabled options. Outputs
 * include the version and size of each value. Fields are native C values,
 * not a wire representation. No append without a new size/version. */
#define XIAOTAI_MEDIA_LOCAL_VERSION 1U
#define XIAOTAI_MEDIA_LOCAL_CLIPS 1U
#define XIAOTAI_MEDIA_LOCAL_SCORES 2U
#define XIAOTAI_MEDIA_CLIP_MIN_SAMPLES 32000U
#define XIAOTAI_MEDIA_CLIP_MAX_SAMPLES 960000U
#define XIAOTAI_MEDIA_HOLDOFF_MAX_MS 86400000U
#define XIAOTAI_MEDIA_SCORE_MAX_PPM 1000000U

typedef struct {
    uint16_t version;
    uint16_t bytes;
    uint32_t flags;            /* one or both LOCAL_CLIPS and LOCAL_SCORES */
    uint32_t max_samples;      /* upper bound for one clip, mono samples */
    uint32_t holdoff_ms;       /* minimum quiet interval after a recording */
    uint32_t threshold_ppm;    /* score threshold in millionths */
} xiaotai_media_local_options_t;

typedef struct {
    uint16_t version;
    uint16_t bytes;
    uint32_t flags;            /* active options */
    uint64_t generation;
    uint64_t samples;          /* accepted capture samples since start */
    uint64_t gaps;             /* discontinuities in the capture clock */
    uint64_t dropped_samples;  /* capacity drops, never deliberate gating */
    uint64_t scores;           /* completed evaluations */
    uint64_t detections;       /* threshold crossings */
    uint64_t sequence;         /* latest activity, zero before the first */
    uint32_t score_ppm;        /* last score, zero when scores == 0 */
    uint32_t ready_clips;      /* excludes borrowed clips */
    uint32_t remaining_ms;     /* current holdoff, zero if none */
    uint32_t recording;        /* 1 during active capture, 0 otherwise */
} xiaotai_media_local_status_t;

typedef struct {
    uint16_t version;
    uint16_t bytes;
    uint32_t samples;          /* positive, <= max_samples */
    uint64_t generation;
    uint64_t ticket;           /* nonzero, never reused in this generation */
    uint64_t sequence;         /* nonzero, common to fragments of one activity */
    uint64_t first_sample;     /* zero-based offset in the capture clock */
    const int16_t *pcm;        /* immutable mono PCM16, 16000 Hz, native endian */
} xiaotai_media_local_clip_t;

/* Once, after prepare and before start, opt a capture-only generation into
 * local processing. Require capture, transmit=false, no network audio decode
 * or playback and both video directions OFF. Copy options before returning.
 * For CLIPS use max_samples in [32000,960000] and holdoff_ms in [0,86400000].
 * For SCORES use threshold_ppm in [1,1000000]. Zero the fields of disabled
 * options. The provider may support a smaller range (UNSUPPORTED). NULL,
 * zero generation, wrong version/size, unknown or empty flags
 * or out-of-range options: INVALID. Stale generation, wrong phase, unsuitable
 * configuration or repeat: STATE. Missing capability: UNSUPPORTED. Allocation
 * failure: NO_MEMORY. If old loans still occupy required storage, return
 * BUSY here, before start. On failure remain prepared without the extension.
 * Enabling transmission or loopback while local capture is selected returns
 * STATE. The existing stop(generation, drain_ms) releases the devices. */
xiaotai_media_status_t xiaotai_media_enable_local(
    uint64_t generation, const xiaotai_media_local_options_t *options);

/* Running local generation only. Nonblocking, bounded to one snapshot or
 * one complete clip per call. Only OK writes out, including version/bytes.
 * NULL or zero generation: INVALID. Inactive/stale generation, or taking
 * a clip without CLIPS: STATE. Fault: IO. Counters saturate; a discontinuity
 * ends the current segment. Never overwrite a loan or block capture when
 * capacity runs out. Count dropped samples instead. */
xiaotai_media_status_t xiaotai_media_get_local_status(
    uint64_t generation, xiaotai_media_local_status_t *out);

/* Take the oldest ready clip into a zero-initialized descriptor. A nonempty
 * descriptor returns INVALID. Empty queue returns BUSY, without waiting.
 * The control owner may lend the bytes to a worker. It must synchronize
 * with all readers before returning the loan exactly once. */
xiaotai_media_status_t xiaotai_media_take_local_clip(
    uint64_t generation, xiaotai_media_local_clip_t *out);

/* Applies even after stop, timeout or preemption. Stop fences new takes,
 * discards unborrowed data and retires the generation as usual. It must
 * not wait for a borrower, free/overwrite lent samples or retain hardware
 * for a loan. Keep retired storage isolated until return. A new generation
 * may use fresh storage or report BUSY; it never inherits an old loan.
 * NULL, zero generation, malformed or cleared descriptor: INVALID. A stale
 * ticket, generation mismatch or already returned copy: STATE. Only the
 * original, unmodified values identify a loan. Compare fields, not padding.
 * A well-formed but altered descriptor returns STATE. On OK clear the descriptor
 * and schedule erasure before reuse. Errors change nothing. The assembly
 * returns every loan after joining readers before destroying the pipeline. */
xiaotai_media_status_t xiaotai_media_return_local_clip(
    uint64_t generation, xiaotai_media_local_clip_t *clip);

/* Optional inputs of this generation, serialized by the same control task.
 * After prepare default to LIVE for cfg.video != XIAOTAI_VIDEO_OFF, else OFF.
 * OFF does not open a camera. LIVE requires any configured video uplink
 * (MJPEG or H.264). BLACK requires a configured H.264 uplink: release the
 * camera and encode opaque frames without sampling it. For another active
 * format return UNSUPPORTED. LIVE/BLACK without an uplink return STATE.
 *
 * OBSERVE delivers local images only to an assembly-selected local consumer.
 * No consumer or camera capability: UNSUPPORTED. Require a camera lease.
 * No transmit, decode_audio, playback, down_video or loopback. For observation
 * alone prepare a video uplink, then select OBSERVE before start. To combine
 * with enable_local, prepare capture only with both video directions OFF,
 * enable_local, then select OBSERVE. Order matters; enable_local never opens
 * a camera. A generation started with OBSERVE may toggle OBSERVE <-> OFF,
 * never LIVE/BLACK. Other running generations cannot switch into OBSERVE.
 * Changes between local and published video require stop and a new generation.
 * While OFF or OBSERVE, take(VIDEO) returns XIAOTAI_FRAME_INACTIVE.
 *
 * Silence requires capture. It gates microphone transmission only (send
 * zero samples with the original cadence); it cannot enable capture, reopen
 * set_capture, or alter local clips or scores. */
typedef enum {
    XIAOTAI_MEDIA_CAMERA_OFF = 0,
    XIAOTAI_MEDIA_CAMERA_LIVE,
    XIAOTAI_MEDIA_CAMERA_BLACK,
    XIAOTAI_MEDIA_CAMERA_OBSERVE
} xiaotai_media_camera_gate_t;

/* Prepared or running. Never call on a frame task. Idempotent, including
 * changing just silence with the current camera setting. Zero generation
 * or unknown enum: INVALID. Stale generation, wrong phase or incompatible
 * configuration: STATE. Unavailable mode: UNSUPPORTED. These failures
 * preserve both settings. On OK fence takes affected by either change
 * before returning. After a switch resume H.264 on a key frame. On OFF or
 * BLACK success all camera borrows and the camera have been released.
 * A hardware failure (IO) or unfinished handoff (BUSY) is fail-closed:
 * suppress camera publication, keep the microphone silent if either the
 * old or the requested setting was silent. Never roll back to live pixels.
 * Retain leases until stop has joined the workers; retry on a fresh
 * generation. Control may wait for hardware. */
xiaotai_media_status_t xiaotai_media_set_inputs(uint64_t generation, bool silence,
                                               xiaotai_media_camera_gate_t camera);

/* Running playback. end=true seals the current downlink burst (including a
 * short final packet); end=false only queries it. Neither blocks. Repeating
 * end is harmless. Without a seal, drained=false, even at startup or during
 * underrun. Sealing an empty burst with no outstanding output immediately
 * gives drained=true. Otherwise wait for all admitted downlink data, decoder
 * and in-flight writes, including the last such sample's device playout time.
 * All policies exclude filler silence and independent prompt tails from this
 * condition. A new admitted packet clears the seal and drained flag without
 * discarding prior audio. Successful flush discards the pending burst and
 * clears the seal and drained flag; it does not reset prompt completion.
 * completed is the last prompt generation to finish at least one repetition,
 * initially zero. Reset both results on start. INVALID for NULL or overlapping
 * outputs or zero generation. STATE for stale generation or wrong phase/path.
 * IO for playback failure. No writes on error. Serialize with flush and
 * prompt operations on the control task. */
xiaotai_media_status_t xiaotai_media_playback_progress(uint64_t generation, bool end,
                                                      bool *drained, uint64_t *completed);

#define XIAOTAI_MEDIA_PROMPT_MIN_HZ 8000U
#define XIAOTAI_MEDIA_PROMPT_MAX_HZ 48000U
#define XIAOTAI_MEDIA_PROMPT_MAX_BYTES 2097152U

/* One replaceable local memory asset for play_prompt, prompt_start and
 * mix_start. No queue or implicit playback. Copy a complete RIFF/WAVE
 * (signed PCM16 LE, 1 or 2 channels, inclusive PROMPT_MIN_HZ..PROMPT_MAX_HZ,
 * whole file at most PROMPT_MAX_BYTES). For raw mono PCM16 LE at 8000 or
 * 16000 Hz, prepend a standard 44-byte PCM WAV header with matching rate
 * and chunk sizes. Raw samples alone are invalid.
 * IDs >= XIAOTAI_MEDIA_PROMPT_BUILTIN_MIN return
 * INVALID. Immutable built-ins cannot be overwritten or shadowed. Any
 * other nonzero ID replaces the previous dynamic asset. Erase it via
 * (0,NULL,0), returning OK even if already empty. Erase at assembly teardown.
 * Idle or running playback, BUSY during a live mix or idle prompt, STATE in other phases.
 * INVALID on malformed input, UNSUPPORTED for an unknown format, NO_MEMORY
 * on exhaustion. Errors preserve the old asset. Use from the serial control
 * task only, never in a frame callback. */
xiaotai_media_status_t xiaotai_media_load_prompt(uint32_t asset_id, const uint8_t *wav, size_t bytes);

#ifdef __cplusplus
}
#endif
