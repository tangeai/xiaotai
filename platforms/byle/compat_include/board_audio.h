#ifndef XIAOTAI_COMPAT_BOARD_AUDIO_H
#define XIAOTAI_COMPAT_BOARD_AUDIO_H

#include "byle_compat.h"
#include "xiaotai_board_audio.h"

const xiaotai_board_audio_adapter_t *xiaotai_board_audio_adapter(void);

/* Prompt/ringtone path: 8 kHz mono PCM, mutually exclusive with media. */
bk_err_t xiaotai_board_prompt_audio_start(void);
int xiaotai_board_prompt_audio_write(const int16_t *samples, size_t frames);
void xiaotai_board_prompt_audio_stop(void);

#endif
