// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stddef.h>
#define REC_SPEECH_WAV_MAX (2u * 1024u * 1024u)
#define REC_SPEECH_RATE 16000u
typedef struct {
    unsigned char *storage;
    size_t bytes;
    const unsigned char *pcm;
    size_t frames, output_samples;
    unsigned rate, channels;
} RecSpeechAudio;
/* Parsing borrows PCM from the input WAV. */
int rec_speech_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out);
/* Complete files only. Prompt output is resampled one block at a time. */
int rec_prompt_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out);
size_t rec_speech_pcm(const RecSpeechAudio *audio,size_t first,int16_t *out,size_t capacity);
