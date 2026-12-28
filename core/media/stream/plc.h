// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/media.h"

typedef struct {
    int16_t history[XIAOTAI_MEDIA_BOARD_FRAME], tail;
    unsigned samples, losses;
    bool valid;
} Plc;

/* One owner per mono stream. Use 160 (8 kHz) or 320 (16 kHz) samples
 * per 20 ms frame. Reset on discontinuity or format change. */
bool xt_plc_init(Plc *p, unsigned samples);
/* Exactly one frame of PCM (including decoded Opus) or A-law. Both NULL
 * signal loss. Output is linear PCM and may alias the PCM input. */
void xt_plc_frame(Plc *p, const int16_t *pcm, const uint8_t *alaw, int16_t *out);

/* For variable-size callers. Counts are samples (one byte per A-law
 * sample). Only two NULL inputs with zero samples denote a loss.
 * Invalid frames leave state and output unchanged.
 * For Opus, forward XT_JITTER_MISSING to the decoder's native PLC.
 * Feed decoded PCM here only when using this fallback instead. */
bool xt_plc_frame_checked(Plc *p, const int16_t *pcm, const uint8_t *alaw,
                          size_t samples, int16_t *out, size_t capacity);
