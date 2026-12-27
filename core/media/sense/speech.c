// SPDX-License-Identifier: MIT
#include "speech.h"
#include <errno.h>
#include <string.h>
static uint16_t le16(const unsigned char *p) { return (uint16_t)p[0]|((uint16_t)p[1]<<8); }
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static int supported_rate(unsigned rate) {
    return rate>=8000u && rate<=48000u;
}
static int parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out,int prompt) {
    if(!out)return -EINVAL;
    memset(out,0,sizeof(*out));
    if(!data)return -EINVAL;
    if(bytes<44u||bytes>REC_SPEECH_WAV_MAX||memcmp(data,"RIFF",4)||memcmp(data+8,"WAVE",4))
        return -EPROTO;
    /* Only the two documented streaming encoders may leave sizes unpatched.
     * A normal RIFF always has to fit the fully received response exactly. */
    uint32_t riff=le32(data+4);
    int streaming=riff==UINT32_MAX||riff==2147483583u;
    if(prompt&&streaming)return -EPROTO;
    int placeholder=0;
    if(!streaming&&riff!=bytes-8u)return -EPROTO;
    unsigned rate=0,channels=0;int have_format=0,have_data=0;
    const unsigned char *pcm=NULL;size_t pcm_bytes=0;
    for(size_t at=12u;at<bytes;) {
        if(bytes-at<8u)return -EPROTO;
        uint32_t size=le32(data+at+4);size_t start=at+8u;
        if(!memcmp(data+at,"data",4) &&
           ((riff==UINT32_MAX&&size==UINT32_MAX)||(riff==2147483583u&&size==2147483547u))) {
            size=(uint32_t)(bytes-start);
            placeholder=1;
        }
        if(size>bytes-start)return -EPROTO;
        if(!memcmp(data+at,"fmt ",4)) {
            if(have_format++||size<16u)return -EPROTO;
            channels=le16(data+start+2);rate=le32(data+start+4);
            if(le16(data+start)!=1u||!(channels==1u||channels==2u)||
               !supported_rate(rate)||le16(data+start+14)!=16u||
               le16(data+start+12)!=channels*2u||le32(data+start+8)!=rate*channels*2u)
                return -ENOTSUP;
        } else if(!memcmp(data+at,"data",4)) {
            if(!have_format||have_data++)return -EPROTO;
            pcm=data+start;pcm_bytes=size;
        }
        size_t padded=(size_t)size+(size&1u);
        if(padded>bytes-start)return -EPROTO;
        at=start+padded;
    }
    if(!have_format||!have_data||!pcm_bytes||pcm_bytes%(channels*2u))return -EPROTO;
    size_t frames=pcm_bytes/(channels*2u);
    if(streaming&&!placeholder)return -EPROTO;
    size_t samples=(size_t)(((uint64_t)frames*REC_SPEECH_RATE)/rate);
    if(!samples)return -EPROTO;
    if(!prompt&&samples>REC_SPEECH_WAV_MAX/sizeof(int16_t))return -E2BIG;
    out->pcm=pcm;out->bytes=bytes;out->frames=frames;out->rate=rate;out->channels=channels;
    out->output_samples=samples;
    return 0;
}
int rec_speech_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out) {
    return parse(data,bytes,out,0);
}
int rec_prompt_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out) {
    return parse(data,bytes,out,1);
}
static int32_t mono(const RecSpeechAudio *audio,size_t index) {
    if(index>=audio->frames)index=audio->frames-1u;
    const unsigned char *p=audio->pcm+index*audio->channels*2u;
    int32_t value=(int16_t)le16(p);
    return audio->channels==2u?(value+(int16_t)le16(p+2))/2:value;
}
size_t rec_speech_pcm(const RecSpeechAudio *audio,size_t first,int16_t *out,size_t capacity) {
    if(!audio||!out||!audio->pcm||!audio->frames||!supported_rate(audio->rate)||
       (audio->channels!=1&&audio->channels!=2)||
       first>=audio->output_samples)return 0;
    size_t count=audio->output_samples-first;if(count>capacity)count=capacity;
    for(size_t j=0;j<count;++j) {
        uint64_t start=(uint64_t)(first+j)*audio->rate;
        int64_t value=0;
        if(audio->rate<REC_SPEECH_RATE) {
            size_t index=(size_t)(start/REC_SPEECH_RATE);unsigned part=(unsigned)(start%REC_SPEECH_RATE);
            value=((int64_t)mono(audio,index)*(REC_SPEECH_RATE-part)+
                   (int64_t)mono(audio,index+1u)*part)/REC_SPEECH_RATE;
        } else {
            /* Area averaging before decimation; no full-size PCM copy and
             * no nearest-sample downsampling of 24/44.1/48 kHz responses. */
            uint64_t end=start+audio->rate;
            for(uint64_t pos=start;pos<end;) {
                size_t index=(size_t)(pos/REC_SPEECH_RATE);
                uint64_t limit=((uint64_t)index+1u)*REC_SPEECH_RATE;
                if(limit>end)limit=end;
                value+=(int64_t)mono(audio,index)*(int64_t)(limit-pos);pos=limit;
            }
            value/=audio->rate;
        }
        out[j]=(int16_t)value;
    }
    return count;
}
