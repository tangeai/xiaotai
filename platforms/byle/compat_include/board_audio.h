#ifndef XIAOTAI_COMPAT_BOARD_AUDIO_H
#define XIAOTAI_COMPAT_BOARD_AUDIO_H

#include "byle_compat.h"
#include "xiaotai_board_audio.h"

const xiaotai_board_audio_adapter_t *xiaotai_board_audio_adapter(void);

/* Prompt/ringtone path: 8 kHz mono PCM, mutually exclusive with media. */
bk_err_t xiaotai_board_prompt_audio_start(bool manual);
int xiaotai_board_prompt_audio_write(const int16_t *samples, size_t frames);
void xiaotai_board_prompt_audio_stop(void);

/* Diagnostics for the audio arbiter: the board is the only place that knows the
 * DAC way and amplifier state. Observation only, no side effects. */
bool xiaotai_board_audio_dac_open(void);
bool xiaotai_board_audio_pa_muted(void);

#endif
