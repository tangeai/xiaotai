// SPDX-License-Identifier: MIT
#pragma once
/* AW88298 mono speaker amplifier with a digital input, and an ES7210 ADC, on
 * one I2C control bus and one I2S port: a playback part and a capture part of
 * the same group (xiaotai/hal.h). Opening either starts both chips and the
 * clocks, closing both stops them.
 *
 * Playback is 2 slots of PCM16, 32 bits each on the wire so that both
 * directions share one bit clock. The amplifier is muted until the output
 * is enabled, and muted again before the output closes.
 * Capture is 4 TDM slots of PCM16 in the ES7210's wire
 * order MIC1, MIC3, MIC2, MIC4: the microphone and the echo reference are at
 * the two slots named below, the others are unused. */
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_audio_input;
struct xiaotai_audio_output;

typedef struct {
    xiaotai_i2c_bus_t *bus;
    uint8_t address;                   /* 7-bit 1..0x7f, distinct from ADCs; 0: 0x36 */
    uint32_t i2c_hz;                   /* 0: the bus speed */
    int i2s_port;
    int mclk_pin, bclk_pin, ws_pin, din_pin, dout_pin;
    uint32_t rate_hz;                  /* non-zero */
    uint16_t mclk_multiple;            /* MCLK = rate * this; 0: 256 */
    uint8_t dma_descriptors;           /* 0: 6 */
    uint16_t dma_frames;               /* 0: 240 */
    uint8_t amp_gain_db;               /* 0..30: fixed gain compensated by DAC attenuation */
    int8_t mic_gain_db;                /* after open(), 0..30 */
    uint8_t group;                     /* non-zero */
    /* ES7210: distinct 7-bit addresses 0x40..0x43, probed in this order at
     * open; at least one. Slots are physical TDM positions 0..3 and differ. */
    uint8_t adc_addresses[4];
    uint8_t adc_address_count;         /* 1..4 */
    uint8_t mic_slot, reference_slot;
} xiaotai_audio_aw88298_config_t;

/* [board] Creates both parts without touching the hardware. The configuration
 * is copied; the bus is borrowed and must outlive both parts. Invalid arguments
 * (including duplicate slots or addresses) return XIAOTAI_ERR_INVALID_ARG.
 * Failure leaves *input and *output unchanged. On success the parts live
 * for the whole run. */
xiaotai_err_t xiaotai_audio_aw88298_create(const xiaotai_audio_aw88298_config_t *config,
                                           const struct xiaotai_audio_input **input,
                                           const struct xiaotai_audio_output **output);
/* [any] Diagnostics: open state, counters, one line per write().
 * write is a xiaotai_hal_write_fn_t. */
void xiaotai_audio_aw88298_report(const struct xiaotai_audio_input *input,
                                  void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
