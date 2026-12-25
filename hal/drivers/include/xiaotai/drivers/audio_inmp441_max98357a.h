// SPDX-License-Identifier: MIT
#pragma once
/* INMP441 microphone and MAX98357A amplifier, each on an I2S controller of its
 * own, as one capture part and one playback part of the same group
 * (xiaotai/hal.h). Neither chip has a control bus or a loopback output: the
 * samples travel through the chip's PCM streams (xiaotai/port/pcm.h), and
 * gain, volume and mute are applied to the samples here.
 *
 * Capture is 2 slots of PCM16: the microphone, then what the amplifier was
 * being sent at that moment (echo reference, after volume and mute), paired by
 * the stream timestamps with the reference about 2 ms early, never late. One
 * read takes at most 640 frames. Microphone gain is 0..30 dB over the upper 16
 * bits of the converter's word, 6 dB after create(), with its DC offset removed
 * and the result saturated.
 *
 * Playback is 1 slot of PCM16, repeated by the port in both slots on the wire
 * because the channel the amplifier picks depends on its SD_MODE strap. Volume
 * is linear in dB; 0 % is silent. No pin switches the amplifier: while the
 * output is not enabled the part sends silence. */
#include <stdint.h>
#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_audio_input;
struct xiaotai_audio_output;

typedef struct {
    /* Capability table of the chip. It must publish XIAOTAI_CHIP_PCM with
     * capture, playback and reference modes. */
    xiaotai_chip_query_t query;
    uint32_t endpoint;          /* PCM endpoint the assembly routed */
    uint32_t rate_hz;           /* 16000 */
    uint16_t playback_frames;   /* frames the endpoint queues ahead of the speaker; 0: unknown */
    uint8_t group;              /* non-zero */
} xiaotai_audio_inmp441_max98357a_config_t;

/* [board] Creates both parts without touching the hardware. The configuration
 * is copied; the parts live for the whole run. One pair per firmware.
 * XIAOTAI_ERR_INVALID_ARG: a NULL argument, another rate or group 0.
 * XIAOTAI_ERR_NOT_SUPPORTED: the chip does not publish the PCM modes above.
 * XIAOTAI_ERR_INVALID_STATE: already created. On failure *input and *output
 * are left unchanged. */
xiaotai_err_t xiaotai_audio_inmp441_max98357a_create(const xiaotai_audio_inmp441_max98357a_config_t *config,
                                                     const struct xiaotai_audio_input **input,
                                                     const struct xiaotai_audio_output **output);
/* [any] Diagnostics: open state, counters. write is a xiaotai_hal_write_fn_t. */
void xiaotai_audio_inmp441_max98357a_report(const struct xiaotai_audio_input *input,
                                            void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
