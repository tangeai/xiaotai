#ifndef RECOGNITION_SPEECH_INTERNAL_H
#define RECOGNITION_SPEECH_INTERNAL_H
#include "recognition_internal.h"
#define REC_SPEECH_WAV_MAX (8u * 1024u * 1024u)
#define REC_SPEECH_SECONDS_MAX 180u
#define REC_SPEECH_RATE 16000u
typedef struct {
    unsigned char *storage;
    size_t bytes;
    const unsigned char *pcm;
    size_t frames, output_samples;
    unsigned rate, channels;
} RecSpeechAudio;
/* Parsing borrows PCM from the input WAV. A successful fetch transfers
 * ownership of the download buffer to out for rec_speech_audio_clear(). */
int rec_speech_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out);
size_t rec_speech_pcm(const RecSpeechAudio *audio,size_t first,int16_t *out,size_t capacity);
int rec_speech_fetch(const RecCredentials *credentials,const char *request_id,
                     const char *item_id,const RecHttpControl *control,
                     RecSpeechAudio *out);
void rec_speech_audio_clear(RecSpeechAudio *audio);
#endif
