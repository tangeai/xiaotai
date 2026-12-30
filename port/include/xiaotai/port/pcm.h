// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"
#include "xiaotai/port/i2c.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PCM_API_VERSION_MAJOR 1U
#define XIAOTAI_PCM_API_VERSION_MINOR 3U
#define XIAOTAI_PCM_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_PCM_CAPTURE 1U
#define XIAOTAI_PCM_PLAYBACK 2U
#define XIAOTAI_PCM_REFERENCE 4U

typedef xiaotai_stream_ops_t xiaotai_pcm_ops_t;

/* Optional 1.1 control bits, never stream modes. Check the bit, minor,
 * full ops_size and callback before using the extension. Playback controls
 * take an open playback stream. VOLUME advertises the set_volume entry,
 * whose availability depends on the stream. Discard drops queued samples, not jobs.
 * Observe copies hardware measurements for a live capture loan only.
 * On failure output is unchanged. A missing measurement is NOT_SUPPORTED. */
#define XIAOTAI_PCM_VOLUME 8U
#define XIAOTAI_PCM_DISCARD 16U
#define XIAOTAI_PCM_OBSERVATION 32U

typedef struct {
    uint32_t struct_size;
    uint32_t event, loud; /* 0 or 1 */
    int32_t level_mdb;     /* millidecibels */
} xiaotai_pcm_observation_t;

typedef struct {
    xiaotai_pcm_ops_t stream;
    /* NULL, capture stream or percent outside 0..100: INVALID_ARG.
     * Stopping playback or duplex TX before the first successful
     * open_capture: INVALID_STATE. Otherwise, when VOLUME serves only
     * EXTERNAL_AMP, basic playback without port volume and duplex TX
     * without delegated AMP return NOT_SUPPORTED. */
    xiaotai_err_t (*set_volume)(xiaotai_stream_t *, uint32_t percent);
    xiaotai_err_t (*discard)(xiaotai_stream_t *);
    xiaotai_err_t (*observe)(xiaotai_loan_t *, xiaotai_pcm_observation_t *out);
} xiaotai_pcm_control_ops_t;

/* Optional PCM 1.2 features, never modes. Require major 1, minor >= 2,
 * CAPTURE | PLAYBACK | DUPLEX, all seven stream entries, the full duplex
 * table and open_duplex/open_capture/status. TDM4 adds four-slot RX.
 * Require limit >= one RX frame (4 bytes, 8 with TDM4).
 * Either external device requires TDM4 and bind_device/start_device.
 * ADC requires set_gain, AMP requires set_amp and VOLUME + base.set_volume.
 * AMP uses the 1.1 set_volume rules above. Check each requested bit.
 * Missing support: NOT_SUPPORTED, no substitution.
 * No new bits means the original tables and semantics still apply. */
#define XIAOTAI_PCM_DUPLEX       (1U << 6)
#define XIAOTAI_PCM_TDM4         (1U << 7)
#define XIAOTAI_PCM_EXTERNAL_ADC (1U << 8)
#define XIAOTAI_PCM_EXTERNAL_AMP (1U << 9)

/* Optional PCM 1.3 capability only, never a stream.open mode. Require
 * major == 1, minor >= 3, CAPTURE | PLAYBACK | DUPLEX, limit >= 4,
 * full xiaotai_pcm_duplex_ops_t with all seven stream entries and non-NULL
 * open_duplex/open_capture/status. No TDM4, EXTERNAL_* or VOLUME required.
 * Without this bit the 1.2 rules still apply; requesting this endpoint
 * returns XIAOTAI_ERR_NOT_FOUND. */
#define XIAOTAI_PCM_STEREO_64FS (1U << 10)
/* Reserved mode endpoint ID, not a physical endpoint count or range 0..63. */
#define XIAOTAI_PCM_ENDPOINT_STEREO_64FS 64U

/* Philips I2S, signed interleaved S16LE. TX clocks both directions, L/R
 * (4 bytes per frame), zero on starvation. RX in physical slot order,
 * including unused slots. Default stereo: 2x16, WS 16, BCLK 32fs.
 * 4 slots: left-aligned TDM 4x16, WS 32, BCLK 64fs, TX 2x32 with low
 * zeros. Bit n means physical slot n. rx_mask selects ALL slots (3 or 15).
 * mic_mask is a nonempty subset of rx_mask. reference_mask is one disjoint
 * bit in rx_mask, except that the stereo 64fs endpoint also permits zero.
 *
 * XIAOTAI_PCM_ENDPOINT_STEREO_64FS is open_duplex only (base open:
 * XIAOTAI_ERR_NOT_FOUND). Excludes other endpoints and basic streams on
 * the same controller in either order (XIAOTAI_ERR_BUSY). rx_slots != 2,
 * rx_mask != 3 or external != 0: XIAOTAI_ERR_INVALID_ARG.
 * Both directions: two Philips 32-bit slots, WS 32, interleaved signed
 * S16LE [L, R] in memory (4 bytes/frame; bytes and capacity multiples of 4).
 * TX puts each sample in bits 31..16 and zeros bits 15..0. RX takes bits
 * 31..16 in physical order even for unused slots, discarding the low 16
 * without rounding. Check rate_hz * 64 for overflow (XIAOTAI_ERR_INVALID_SIZE);
 * open_capture verifies exact BCLK = 64 * rate_hz (XIAOTAI_ERR_INVALID_RESPONSE
 * on mismatch).
 *
 * Positive rate and MCLK ratio, exact clocks only. 8/16 kHz at 256fs are
 * reference profiles. Other positive combinations depend on the endpoint.
 * Nonzero external requires four slots. The endpoint selects the device
 * adapters. A role not delegated here remains under caller control. */
typedef struct {
    uint32_t struct_size, endpoint, controller;
    int32_t mclk_pin, bclk_pin, ws_pin, din_pin, dout_pin; /* distinct, >= 0 */
    uint32_t rate_hz, mclk_multiple, sample_bits; /* 16 valid bits */
    uint32_t rx_slots, rx_mask, mic_mask, reference_mask;
    uint32_t dma_descriptors, dma_frames; /* positive, per direction */
    uint32_t settle_ms; /* once before first RX, zero for none, < UINT32_MAX */
    uint32_t external; /* requested EXTERNAL_ADC and/or EXTERNAL_AMP, else zero */
} xiaotai_pcm_duplex_config_t;

/* One resolved device on an already serialized I2C route. Transfer only,
 * no second open or close by PCM. Use the unshifted address and respect
 * the supplied speed ceiling. No duplicate address on the same controller.
 * Copy the descriptor. Borrow bus and i2c from successful bind
 * through successful TX close, even if start fails. No hardware I/O at bind. */
typedef struct {
    uint32_t struct_size, role; /* exactly one requested EXTERNAL_* bit */
    uint32_t controller, address, hz; /* 0x08..0x77, 1..400000 Hz */
    /* 0..30 whole dB, otherwise INVALID_ARG. Fixed PA compensation must
     * be exact (else NOT_SUPPORTED). Initial mic gain follows set_gain. */
    int32_t gain_db;
    xiaotai_i2c_t *bus;
    const xiaotai_i2c_ops_t *i2c;
} xiaotai_pcm_device_t;

/* Atomic task snapshot. Counters wrap modulo 2^32, persist across RX
 * restarts. Only fields with their known bit (EXTERNAL_AMP for both flags,
 * VOLUME for percent, EXTERNAL_ADC for mic_gain_db) are confirmed, others
 * read zero. An uncertain write clears its bit until a successful retry. */
typedef struct {
    uint32_t struct_size, rx_overruns, tx_underruns, known;
    uint32_t enabled, muted, percent;
    int32_t mic_gain_db; /* actual applied whole dB when EXTERNAL_ADC is known */
} xiaotai_pcm_status_t;

/* Task calls only. Serialize management, quiesce before close. One RX
 * reader and one TX writer may run concurrently. ISR code, placement,
 * counters and DMA stay private. Base open and duplex reserve conflicting
 * routes exclusively (BUSY either way). For the seven new 1.2 entries,
 * base stream, wrong direction or stopping: INVALID_STATE.
 * All failures leave outputs intact.
 * NULL, malformed fields, misaligned address: INVALID_ARG. Short structures,
 * size overflow or invalid byte counts: INVALID_SIZE. Unavailable endpoint:
 * NOT_FOUND. Allocation: NO_MEM. Deadline: TIMEOUT. Hardware: XIAOTAI_FAIL.
 *
 * Use base.stream for I/O and close. Address alignment on each side is a
 * power of two >= 2. 0 < bytes <= capacity <= limit, both multiples of
 * 2 * channels (RX 4/8, TX 4). One read-only RX loan until release succeeds,
 * one TX job with copied info and borrowed input until wait or cancel succeeds.
 * No TX submit or control writes until the first successful open_capture.
 * RX timeout gives no loan. A completed TX reports result and produced = 0.
 * TIMEOUT retains pending work and offsets. Successful cancel discards only
 * the remainder. Fatal I/O stops admission, reap then close and reopen.
 * Close RX before TX. Any close failure (including BUSY for live RX, loan
 * or job) retains the handle, outstanding borrows and unreleased resources.
 * Only reap, close children or retry close. TX close stops both directions,
 * mutes and stops devices before releasing clocks. Never double-destroy
 * consumed subobjects. Destroy the stream only on successful close.
 * See docs/framework/chip-interface.md for sequencing and recovery. */
typedef struct {
    xiaotai_pcm_control_ops_t base;
    /* Copy config, reserve both directions and staging, start TX clocks only. */
    xiaotai_err_t (*open_duplex)(const xiaotai_pcm_duplex_config_t *config,
                                 xiaotai_stream_t **tx, uint32_t *alignment);
    /* Bind once per requested role before its start. Start AMP muted with
     * power gated during construction, then ADC with reference at 0 dB.
     * Failed hardware start requires TX close, with clocks kept for cleanup. */
    xiaotai_err_t (*bind_device)(xiaotai_stream_t *tx, const xiaotai_pcm_device_t *device);
    xiaotai_err_t (*start_device)(xiaotai_stream_t *tx, uint32_t role);
    /* After devices are ready, verify shared clock (mismatch: INVALID_RESPONSE),
     * settle and enable RX. Reopen cycles only RX, leaving TX continuous. */
    xiaotai_err_t (*open_capture)(xiaotai_stream_t *tx, xiaotai_stream_t **rx, uint32_t *alignment);
    xiaotai_err_t (*status)(xiaotai_stream_t *tx, xiaotai_pcm_status_t *out);
    /* Mic slots only. Reject requests outside 0..30 whole dB with INVALID_ARG
     * before quantization. Apply the greatest supported whole-dB setting
     * <= request (3 dB steps: 25 -> 24). Report it via status.mic_gain_db. */
    xiaotai_err_t (*set_gain)(xiaotai_stream_t *tx, int32_t mic_gain_db);
    /* Independent 0/1 requests, initially 0/0. Effective mute = !enabled
     * || muted. Repeating a confirmed pair succeeds without I/O. For a
     * delegated AMP, base.set_volume maps 0 to -96 dB and 1..100 to
     * (percent - 100) / 2 dB without changing the mute request. */
    xiaotai_err_t (*set_amp)(xiaotai_stream_t *tx, uint32_t enabled, uint32_t muted);
} xiaotai_pcm_duplex_ops_t;

#ifdef __cplusplus
}
#endif
