#ifndef XIAOTAI_AUDIO_ARBITER_H
#define XIAOTAI_AUDIO_ARBITER_H

#include <stdbool.h>
#include <stdint.h>

/* Phase 1: observation only.
 *
 * The product and the Byle SDK both drive the same audio hardware, and the two
 * independent resources involved are easy to conflate:
 *
 *   ADC / microphone : KWS listening and product media are mutually exclusive.
 *                      A prompt does NOT need the microphone, so "prompt playing
 *                      while KWS still listens" is legal and normal.
 *   DAC / amplifier  : prompts and product media are mutually exclusive; only
 *                      one of them may own the output at a time.
 *
 * Modelling these as one owner produced exactly one false conflict on hardware
 * (build 64): the wake engine re-claimed the single slot 97 ms into a prompt,
 * because it was still running - and it was supposed to be. This module tracks
 * the two resources separately, records who the product believes owns each one,
 * and reports where the SDK behaves outside that claim. It never blocks,
 * reorders or repairs anything.
 */

typedef enum {
    XIAOTAI_AUDIO_OWNER_NONE = 0,
    XIAOTAI_AUDIO_OWNER_KWS,      /* wake engine holds the microphone */
    XIAOTAI_AUDIO_OWNER_PROMPT,   /* board prompt path holds the output */
    XIAOTAI_AUDIO_OWNER_DIALOGUE, /* product media holds output and microphone */
} xiaotai_audio_owner_t;

enum {
    XIAOTAI_AUDIO_VIOLATION_TRANSITION = 1U << 0, /* acquire/release out of order */
    XIAOTAI_AUDIO_VIOLATION_PA_MUTED   = 1U << 1, /* we play, the amplifier is off */
    XIAOTAI_AUDIO_VIOLATION_DAC_CLOSED = 1U << 2, /* we own output, DAC is closed */
    XIAOTAI_AUDIO_VIOLATION_ADC_SHARED = 1U << 3, /* media owns ADC, KWS also on it */
    XIAOTAI_AUDIO_VIOLATION_DAC_STALE  = 1U << 4, /* nobody owns output, DAC open */
    XIAOTAI_AUDIO_VIOLATION_KWS_LOST   = 1U << 5, /* KWS owns ADC, engine not up */
    XIAOTAI_AUDIO_VIOLATION_MIC_LOST   = 1U << 6, /* media owns ADC, KWS still on it */
};

/* Snapshot of what the platform can actually observe. `auto_mute` is not
 * readable from the SDK, so its effect (PA muted while we play) is what gets
 * detected instead. */
typedef struct {
    bool kws_running;
    bool mic_open;
    bool dac_open;
    bool pa_muted;
    bool audio_running;
} xiaotai_audio_observation_t;

typedef struct {
    xiaotai_audio_owner_t adc;   /* microphone owner */
    xiaotai_audio_owner_t dac;   /* output owner */
    uint32_t transitions;
    uint32_t violations;
    uint32_t updated_ms;
    uint8_t pending;         /* violation bits seen but not yet reported */
    uint8_t pending_samples; /* consecutive observations of `pending` */
} xiaotai_audio_arbiter_t;

/* A conflict must persist for this many observations (100 ms each) before it is
 * reported, so transition windows and one-off races stay quiet. */
#define XIAOTAI_AUDIO_GUARD_HOLD 3U
/* While a conflict persists, report at most once per window. */
#define XIAOTAI_AUDIO_REPORT_MS 2000U

void xiaotai_audio_arbiter_init(xiaotai_audio_arbiter_t *arbiter);
bool xiaotai_audio_arbiter_allows_adc(xiaotai_audio_owner_t from,
                                      xiaotai_audio_owner_t to);
bool xiaotai_audio_arbiter_allows_dac(xiaotai_audio_owner_t from,
                                      xiaotai_audio_owner_t to);
bool xiaotai_audio_arbiter_acquire_adc(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms);
bool xiaotai_audio_arbiter_acquire_dac(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms);
void xiaotai_audio_arbiter_release_adc(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms);
void xiaotai_audio_arbiter_release_dac(xiaotai_audio_arbiter_t *arbiter,
                                       xiaotai_audio_owner_t owner,
                                       uint32_t now_ms);
uint32_t xiaotai_audio_arbiter_owner_mask(
    const xiaotai_audio_arbiter_t *arbiter,
    const xiaotai_audio_observation_t *now);
/* Returns the violation bits that became reportable with this observation. */
uint32_t xiaotai_audio_arbiter_sample(xiaotai_audio_arbiter_t *arbiter,
                                      const xiaotai_audio_observation_t *now,
                                      uint32_t now_ms);
const char *xiaotai_audio_owner_name(xiaotai_audio_owner_t owner);
/* Text form of a violation mask, comma separated, into `buffer`. */
const char *xiaotai_audio_violation_names(uint32_t mask, char *buffer,
                                          unsigned length);

/* Platform wrappers: gather state, log transitions and conflicts. */
void xiaotai_audio_arbiter_note_adc_acquire(xiaotai_audio_owner_t owner,
                                            const char *reason);
void xiaotai_audio_arbiter_note_adc_release(xiaotai_audio_owner_t owner,
                                            const char *reason);
void xiaotai_audio_arbiter_note_dac_acquire(xiaotai_audio_owner_t owner,
                                            const char *reason);
void xiaotai_audio_arbiter_note_dac_release(xiaotai_audio_owner_t owner,
                                            const char *reason);
/* Call from the control loop; builds the observation from the board and wake
 * modules, then reports anything new. */
void xiaotai_audio_arbiter_check_platform(void);
uint32_t xiaotai_audio_arbiter_violation_count(void);
xiaotai_audio_owner_t xiaotai_audio_arbiter_adc_owner(void);
xiaotai_audio_owner_t xiaotai_audio_arbiter_dac_owner(void);

#endif