// SPDX-License-Identifier: MIT
#pragma once
/* ES8311 mono codec on an I2C control bus and an I2S data port, as one
 * capture part and one playback part of the same group (xiaotai/hal.h):
 * opening either starts the codec and the clocks, closing both stops them.
 * Capture is 2 slots of PCM16: the microphone, then the codec's loopback of
 * what it plays (echo reference). Playback is 2 slots of PCM16; a GPIO or the
 * board's own switch (an I/O expander line) turns the speaker amplifier on.
 *
 * With an ES7210 ADC on the same bus and port (adc_address non-zero), the
 * ES7210 captures and the ES8311 only plays: capture is 4 TDM slots of PCM16
 * in the ES7210's wire order MIC1, MIC3, MIC2, MIC4, taken as microphone,
 * echo reference (MIC3 wired to the speaker), microphone, unused; the gain
 * applies to MIC1 and MIC2. Playback slots are widened to 32 bits on the wire
 * so that both directions share one bit clock. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_audio_input;
struct xiaotai_audio_output;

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
    int amp_pin;                       /* -1: none (or amp below) */
    bool amp_active_low;
    /* amp_pin -1: the board's switch of the amplifier, or NULL for none. */
    xiaotai_err_t (*amp)(void *ctx, bool on);
    void *amp_ctx;
    uint16_t amp_enable_ms;
    int8_t mic_gain_db;                /* after open(), 0..30 */
    uint8_t adc_address;               /* legacy fixed ES7210 address (7-bit); 0: none */
    uint8_t group;                     /* non-zero */

    /* Optional ES7210 probe list. Count 0 ignores the list and slots:
     * keep the fixed adc_address mapping above, or ES8311 full duplex if
     * adc_address is also 0. Count 1..4 requires adc_address == 0. Probe
     * distinct 7-bit addresses 0x40..0x43 in the supplied order at open. */
    uint8_t adc_addresses[4];
    uint8_t adc_address_count;
    /* With a list, both slots are required and distinct. These are physical
     * TDM4 positions 0..3 before DMA compaction (0 is a valid slot). */
    uint8_t mic_slot, reference_slot;
} xiaotai_audio_es8311_config_t;

/* [board] Creates both parts without touching the hardware. The configuration
 * is copied; the parts live for the whole run. */
xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const struct xiaotai_audio_input **input,
                                          const struct xiaotai_audio_output **output);
/* [any] Diagnostics: open state, counters. */
void xiaotai_audio_es8311_report(const struct xiaotai_audio_input *input,
                                 void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
