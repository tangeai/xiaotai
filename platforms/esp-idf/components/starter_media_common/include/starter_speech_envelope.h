#ifndef STARTER_SPEECH_ENVELOPE_H
#define STARTER_SPEECH_ENVELOPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint16_t average;
    bool active;
} starter_speech_envelope_t;

/* Cheap mean absolute amplitude after AEC or decode. Sample one in four at 8 kHz. */
static inline bool starter_speech_sample(starter_speech_envelope_t *envelope,
                                         const int16_t *pcm,size_t count)
{
    if(!pcm||!count)return false;
    uint32_t total=0;
    for(size_t i=0;i<count;i+=4){
        int value=pcm[i];
        total+=(uint32_t)(value<0?-value:value);
    }
    unsigned level=total/((count+3U)/4U);
    envelope->average=(uint16_t)((3U*envelope->average+level)/4U);
    envelope->active=envelope->average>=(envelope->active?115U:230U);
    return envelope->active;
}

static inline uint8_t starter_speech_fade(uint32_t last_loud,uint32_t now)
{
    if(!last_loud)return 0;
    uint32_t age=now-last_loud;
    if(age>=320U)return 0;
    return age<=120U?255U:(uint8_t)((320U-age)*255U/200U);
}

#endif
