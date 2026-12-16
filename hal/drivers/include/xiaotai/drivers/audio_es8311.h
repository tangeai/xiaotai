// SPDX-License-Identifier: MIT
#pragma once
/* ES8311 mono codec on an I2C control bus and an I2S data port, as one
 * capture part and one playback part of the same group (xiaotai/hal.h):
 * opening either starts the codec and the clocks, closing both stops them.
 * Capture is 2 slots of PCM16: the microphone, then the codec's loopback of
 * what it plays (echo reference). Playback is 2 slots of PCM16; an optional
 * GPIO switches the speaker amplifier. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    xiaotai_i2c_bus_t *bus;
    uint8_t address;                   /* 7-bit; 0: 0x18 */
    uint32_t i2c_hz;                   /* 0: the bus speed */
    int i2s_port;
    int mclk_pin, bclk_pin, ws_pin, din_pin, dout_pin;
    uint32_t rate_hz;
    uint16_t mclk_multiple;            /* MCLK = rate * this; 0: 256 */
    uint8_t dma_descriptors;           /* 0: 6 */
    uint16_t dma_frames;               /* 0: 240 */
    int amp_pin;                       /* -1: none */
    bool amp_active_low;
    uint16_t amp_enable_ms;
    int8_t mic_gain_db;                /* after open(), 0..30 */
    uint8_t group;                     /* non-zero */
} xiaotai_audio_es8311_config_t;

/* [board] Creates both parts without touching the hardware. The configuration
 * is copied; the parts live for the whole run. */
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const xiaotai_audio_input_t **input,
                                          const xiaotai_audio_output_t **output);
/* [any] Diagnostics: open state, counters. */
void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx);

#ifdef __cplusplus
}
#endif
