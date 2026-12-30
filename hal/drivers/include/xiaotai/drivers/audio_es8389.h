// SPDX-License-Identifier: MIT
#ifndef XIAOTAI_DRIVERS_AUDIO_ES8389_H
#define XIAOTAI_DRIVERS_AUDIO_ES8389_H
/* ES8389 full duplex on one I2S port. Both parts share a group and clocks:
 * opening either starts both directions, closing both stops them. Stereo
 * 64fs uses two 32-bit wire slots carrying PCM16 at 16 kHz. Capture is
 * microphone then unused (no echo reference); playback is left then right.
 * At run time the input reports gain_db = gain_min_db = gain_max_db = 24
 * and gain_step_db = 0. set_gain_db(24) is an XIAOTAI_OK no-op; any other
 * request returns XIAOTAI_ERR_INVALID_ARG. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_audio_input;
struct xiaotai_audio_output;

/* [board] Synchronous external PA supply switch. The driver serializes
 * calls in task context, never from an ISR or PCM callback. Do not
 * re-enter the pair. Return XIAOTAI_OK or a driver
 * error; the first error is propagated. Off must tolerate repeated calls,
 * including rollback after a failed enable. */
typedef xiaotai_err_t (*xiaotai_audio_es8389_amp_fn_t)(void *ctx, bool on);

typedef struct {
    xiaotai_i2c_bus_t *bus;
    uint8_t address;                   /* 7-bit 0x10; 0: 0x10 */
    uint32_t i2c_hz;                   /* 1..400000; 0: the bus speed in that range */
    int i2s_port;                      /* non-negative controller index */
    /* All five I2S GPIOs must be non-negative and pairwise distinct. */
    int mclk_pin, bclk_pin, ws_pin, din_pin, dout_pin;
    uint32_t rate_hz;                  /* 16000 */
    uint16_t mclk_multiple;            /* 256; 0: 256 */
    uint8_t dma_descriptors;           /* 0: 6 */
    uint16_t dma_frames;               /* 0: 240 */
    /* Required active-high PA enable GPIO >= 0. Assign explicitly:
     * zero initialization selects GPIO0, not an absent pin. */
    int amp_pin;
    bool amp_active_low;               /* must be false */
    /* Optional supply in addition to amp_pin: turn on before raising the
     * GPIO, turn off after lowering it. NULL: no external rail control. */
    xiaotai_audio_es8389_amp_fn_t amp;
    void *amp_ctx;                     /* ignored when amp == NULL */
    uint16_t amp_enable_ms;            /* settling delay after enable; 0: none */
    int8_t mic_gain_db;                /* 24 */
    uint8_t group;                     /* non-zero */
} xiaotai_audio_es8389_config_t;

/* [board] Creates both parts without touching hardware. Copies config;
 * bus and amp_ctx are borrowed for the whole run, as long as both parts live.
 * XIAOTAI_OK publishes both parts. NULL config, bus or result pointers and
 * invalid settings (including mic_gain_db != 24) return XIAOTAI_ERR_INVALID_ARG.
 * Allocation failure returns XIAOTAI_ERR_NO_MEM. Failure leaves both results
 * unchanged.
 *
 * Before either part opens, board assembly (hal/drivers/assembly/audio_pcm.h)
 * must bind stereo 64fs PCM and XIAOTAI_CHIP_GPIO for the required amp_pin.
 * Until binding succeeds, open() returns XIAOTAI_ERR_INVALID_STATE. */
xiaotai_err_t xiaotai_audio_es8389_create(const xiaotai_audio_es8389_config_t *config,
                                          const struct xiaotai_audio_input **input,
                                          const struct xiaotai_audio_output **output);
/* [any] Diagnostics: open state and counters, one line per write().
 * Does nothing if input or write is NULL. */
void xiaotai_audio_es8389_report(const struct xiaotai_audio_input *input,
                                 void (*write)(void *ctx, const char *line), void *ctx);

#ifdef __cplusplus
}
#endif
#endif
