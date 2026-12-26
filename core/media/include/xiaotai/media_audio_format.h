// SPDX-License-Identifier: MIT
#pragma once

/* Audio selection shared by the control and standard-frame interfaces.
 * Directions are relative to the device. These values select formats for
 * a generation, not frame tags, stream numbers or transport codec IDs. */
typedef enum {
    XIAOTAI_AUDIO_UP_PCMA_8K = 0, /* mono G.711 A-law, 20 ms */
    XIAOTAI_AUDIO_UP_ALAW_16K,    /* mono A-law, 20 ms */
    XIAOTAI_AUDIO_UP_OPUS_16K     /* mono Opus, one 20 ms packet */
} xiaotai_audio_uplink_t;

typedef enum {
    XIAOTAI_AUDIO_DOWN_PCMA_8K = 0, /* mono G.711 A-law, up to 40 ms */
    XIAOTAI_AUDIO_DOWN_OPUS_16K,    /* mono Opus, 20 ms decoded at 16 kHz */
    XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET, /* mono Opus, one packet up to 120 ms */
    XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS /* opt-in only, see below */
} xiaotai_audio_downlink_t;

/* PCMA/PCMA remains the zero default. ALAW_16K pairs only with the
 * fixed 20 ms DOWN_OPUS_16K and vice versa. With explicit packet Opus
 * negotiation, select UP_OPUS_16K and/or DOWN_OPUS_16K_PACKET, keeping
 * PCMA in a direction that did not opt in.
 *
 * DOWN_TAGGED_PCMA_OR_OPUS is a separate, explicitly selected receive
 * policy for peers that can send either codec on the same stream. It
 * requires UP_PCMA_8K and support for both downlink formats. Only an
 * explicit PCMA (8 kHz) or packet Opus (16 kHz) tag selects the decoder
 * for a frame. Preserve tags and order. Never guess from payload length,
 * relabel data, or retry a bad frame with the other decoder. All other
 * downlink modes still accept exactly one codec. No other pairs are valid.
 * Selecting a pair never enables a disabled direction. */
typedef struct {
    xiaotai_audio_uplink_t up;
    xiaotai_audio_downlink_t down;
} xiaotai_media_audio_pair_t;
