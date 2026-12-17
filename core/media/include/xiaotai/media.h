// SPDX-License-Identifier: MIT
#pragma once
/* Media (L2): the audio formats the device speaks and the bridge between
 * them. Inside the device audio is 16-bit PCM at 16 kHz, mono; on the network
 * it is G.711 A-law (PCMA) at 8 kHz, mono, always. The bridge turns one 20 ms
 * board frame (320 samples) into one 20 ms network frame (160 bytes) and back.
 *
 * Plain C11, fixed point, no allocation, no RTOS, vendor or RTC header: the
 * same code runs on the host, the Windows sample and every chip. Each bridge
 * belongs to one task (the owner of the call); the sample functions are pure
 * and safe anywhere.
 *
 * The codec and the 2:1 converters come unchanged from 2.x
 * (sdk/xiaotai_media/src/g711.c, resample.c): A-law by table look-up, value
 * for value the ITU-T reference; 16 -> 8 kHz through a 31-tap Hamming
 * low-pass, 8 -> 16 kHz through a 63-tap Blackman sinc. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_MEDIA_BOARD_RATE 16000U
#define XIAOTAI_MEDIA_NET_RATE 8000U
#define XIAOTAI_MEDIA_FRAME_MS 20U
#define XIAOTAI_MEDIA_BOARD_FRAME 320U /* samples of one board frame */
#define XIAOTAI_MEDIA_NET_FRAME 160U   /* bytes (= samples) of one network frame */
/* Longest network frame the downlink takes: 40 ms. */
#define XIAOTAI_MEDIA_NET_FRAME_MAX 320U

/* ---- G.711 A-law ---- */

/* One 16-bit sample to its A-law code; only the 12 most significant bits
 * count, as in the standard. */
uint8_t xiaotai_media_alaw_encode_sample(int16_t pcm);
/* One A-law code to the centre of its interval (16-bit scale). */
int16_t xiaotai_media_alaw_decode_sample(uint8_t code);
void xiaotai_media_alaw_encode(const int16_t *pcm, size_t samples, uint8_t *alaw);
void xiaotai_media_alaw_decode(const uint8_t *alaw, size_t size, int16_t *pcm);

/* ---- 2:1 converters ---- */

#define XIAOTAI_MEDIA_DOWN2_TAPS 31U
#define XIAOTAI_MEDIA_UP2_HISTORY 32U

typedef struct {
    int16_t delay[XIAOTAI_MEDIA_DOWN2_TAPS];
    uint8_t write_index;
    bool emit_phase;  /* true: the next input sample is dropped after filtering */
    bool initialized; /* false: the next sample first fills the whole history */
} xiaotai_media_down2_t;

void xiaotai_media_down2_reset(xiaotai_media_down2_t *down2);
/* count (even) samples in, count / 2 out; 0 for bad arguments. */
size_t xiaotai_media_down2_process(xiaotai_media_down2_t *down2, const int16_t *input, size_t count,
                                   int16_t *output, size_t capacity);

typedef struct {
    int16_t history[XIAOTAI_MEDIA_UP2_HISTORY];
    uint8_t newest;
    bool initialized;
    uint32_t clipped; /* output samples saturated at the 16-bit limits since reset */
} xiaotai_media_up2_t;

/* Fills the history with first, so a stream starts without a step. */
void xiaotai_media_up2_reset(xiaotai_media_up2_t *up2, int16_t first);
/* count samples in, 2 * count out; 0 for bad arguments or before a reset. */
size_t xiaotai_media_up2_process(xiaotai_media_up2_t *up2, const int16_t *input, size_t count, int16_t *output,
                                 size_t capacity);

/* ---- the bridge ---- */

typedef struct {
    uint32_t opens, closes;
    uint32_t frames_up, frames_down; /* board -> network, network -> board */
    uint32_t refused;                /* frames given while closed or of a wrong size */
    uint32_t clipped;                /* board samples saturated by the 8 -> 16 kHz filter */
} xiaotai_media_bridge_stats_t;

typedef struct {
    bool open;
    bool down_primed; /* the 8 -> 16 kHz history holds the stream's first sample */
    xiaotai_media_down2_t down;
    xiaotai_media_up2_t up;
    xiaotai_media_bridge_stats_t stats;
} xiaotai_media_bridge_t;

/* Zeroes the bridge (closed, counters cleared). */
void xiaotai_media_bridge_init(xiaotai_media_bridge_t *bridge);
/* Starts a stream: filters forget the last one. XIAOTAI_ERR_INVALID_STATE when
 * already open. */
xiaotai_err_t xiaotai_media_bridge_open(xiaotai_media_bridge_t *bridge);
/* Ends the stream. Idempotent: true only when it was open. */
bool xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge);
bool xiaotai_media_bridge_is_open(const xiaotai_media_bridge_t *bridge);
/* One board frame (XIAOTAI_MEDIA_BOARD_FRAME samples at 16 kHz) to one network
 * frame (XIAOTAI_MEDIA_NET_FRAME bytes of PCMA at 8 kHz).
 * XIAOTAI_ERR_INVALID_STATE when closed, XIAOTAI_ERR_INVALID_SIZE for another
 * frame length; both counted as refused. */
xiaotai_err_t xiaotai_media_bridge_uplink(xiaotai_media_bridge_t *bridge, const int16_t *pcm, size_t samples,
                                          uint8_t *pcma, size_t capacity, size_t *size);
/* One network frame (1..XIAOTAI_MEDIA_NET_FRAME_MAX bytes of PCMA) to twice
 * as many board samples at 16 kHz. Same errors as the uplink. */
xiaotai_err_t xiaotai_media_bridge_downlink(xiaotai_media_bridge_t *bridge, const uint8_t *pcma, size_t size,
                                            int16_t *pcm, size_t capacity, size_t *samples);

#ifdef __cplusplus
}
#endif
