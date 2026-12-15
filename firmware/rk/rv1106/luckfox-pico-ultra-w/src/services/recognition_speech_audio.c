/* SPDX-License-Identifier: MIT
 * Authenticated finite speech download and strict WAV -> PCM16/16k/mono.
 * Transport never follows a URL supplied by a model or a redirect. */
#include "recognition_speech_internal.h"
#include <curl/curl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint16_t le16(const unsigned char *p) { return (uint16_t)p[0]|((uint16_t)p[1]<<8); }
static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);
}
static int supported_rate(unsigned rate) {
    return rate==8000u||rate==16000u||rate==24000u||rate==32000u||rate==44100u||rate==48000u;
}
int rec_speech_wav_parse(const unsigned char *data,size_t bytes,RecSpeechAudio *out) {
    if(!data||!out)return -EINVAL;
    if(bytes<44u||bytes>REC_SPEECH_WAV_MAX||memcmp(data,"RIFF",4)||memcmp(data+8,"WAVE",4)||
       (uint64_t)le32(data+4)+8u!=bytes)return -EPROTO;
    unsigned rate=0,channels=0;int have_format=0,have_data=0;
    const unsigned char *pcm=NULL;size_t pcm_bytes=0;
    for(size_t at=12u;at<bytes;) {
        if(bytes-at<8u)return -EPROTO;
        uint32_t size=le32(data+at+4);size_t start=at+8u;
        if(size>bytes-start)return -EPROTO;
        if(!memcmp(data+at,"fmt ",4)) {
            if(have_format++||size<16u)return -EPROTO;
            channels=le16(data+start+2);rate=le32(data+start+4);
            if(le16(data+start)!=1u||!(channels==1u||channels==2u)||
               !supported_rate(rate)||le16(data+start+14)!=16u||
               le16(data+start+12)!=channels*2u||le32(data+start+8)!=rate*channels*2u)
                return -ENOTSUP;
        } else if(!memcmp(data+at,"data",4)) {
            if(have_data++)return -EPROTO;
            pcm=data+start;pcm_bytes=size;
        }
        size_t padded=(size_t)size+(size&1u);
        if(padded>bytes-start)return -EPROTO;
        at=start+padded;
    }
    if(!have_format||!have_data||!pcm_bytes||pcm_bytes%(channels*2u))return -EPROTO;
    size_t frames=pcm_bytes/(channels*2u);
    if(frames>(size_t)rate*REC_SPEECH_SECONDS_MAX)return -E2BIG;
    memset(out,0,sizeof(*out));
    out->pcm=pcm;out->bytes=bytes;out->frames=frames;out->rate=rate;out->channels=channels;
    out->output_samples=(size_t)(((uint64_t)frames*REC_SPEECH_RATE)/rate);
    return out->output_samples?0:-EPROTO;
}
static int32_t mono(const RecSpeechAudio *audio,size_t index) {
    if(index>=audio->frames)index=audio->frames-1u;
    const unsigned char *p=audio->pcm+index*audio->channels*2u;
    int32_t value=(int16_t)le16(p);
    return audio->channels==2u?(value+(int16_t)le16(p+2))/2:value;
}
size_t rec_speech_pcm(const RecSpeechAudio *audio,size_t first,int16_t *out,size_t capacity) {
    if(!audio||!out||!audio->pcm||!audio->frames||!supported_rate(audio->rate)||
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
typedef struct {
    unsigned char *data;
    size_t length;
    const RecHttpControl *control;
    int overflow;
} SpeechTransfer;
static int cancelled(const RecHttpControl *c) {
    return c&&((c->stop&&atomic_load(c->stop))||
        (c->submission_enabled&&!atomic_load(c->submission_enabled))||
        (c->cancel_epoch&&atomic_load(c->cancel_epoch)!=c->expected_epoch)||
        (c->binding_epoch&&atomic_load(c->binding_epoch)!=c->expected_binding));
}
static size_t receive(char *bytes,size_t size,size_t count,void *context) {
    SpeechTransfer *t=context;if(cancelled(t->control)||!size||count>SIZE_MAX/size)return 0;
    size_t n=size*count;if(n>REC_SPEECH_WAV_MAX-t->length){t->overflow=1;return 0;}
    /* One bounded allocation, committed as bytes arrive. Growing with realloc
     * can briefly retain 4 MiB + 8 MiB, exceeding the peak memory contract. */
    if(!t->data){t->data=malloc(REC_SPEECH_WAV_MAX);if(!t->data)return 0;}
    memcpy(t->data+t->length,bytes,n);t->length+=n;return n;
}
static int progress(void *context,curl_off_t dt,curl_off_t dn,curl_off_t ut,curl_off_t un) {
    (void)dt;(void)dn;(void)ut;(void)un;return cancelled(((SpeechTransfer *)context)->control);
}
static int server_valid(const char *server) {
    if(!server||strncmp(server,"https://",8)||strlen(server)>450u)return 0;
    CURLU *url=curl_url();if(!url)return 0;
    char *host=NULL,*user=NULL,*query=NULL,*fragment=NULL;
    int valid=curl_url_set(url,CURLUPART_URL,server,0)==CURLUE_OK&&
        curl_url_get(url,CURLUPART_HOST,&host,0)==CURLUE_OK&&host&&*host;
    if(curl_url_get(url,CURLUPART_USER,&user,0)==CURLUE_OK||
       curl_url_get(url,CURLUPART_QUERY,&query,0)==CURLUE_OK||
       curl_url_get(url,CURLUPART_FRAGMENT,&fragment,0)==CURLUE_OK)valid=0;
    curl_free(host);curl_free(user);curl_free(query);curl_free(fragment);curl_url_cleanup(url);return valid;
}
int rec_speech_fetch(const RecCredentials *credentials,const char *request_id,
                     const char *item_id,const RecHttpControl *control,RecSpeechAudio *out) {
    if(!out)return -EINVAL;
    memset(out,0,sizeof(*out));
    if(!credentials||!server_valid(credentials->server)||!rec_id_valid(request_id)||!rec_id_valid(item_id)||
       !credentials->token[0]||strchr(credentials->token,'\r')||strchr(credentials->token,'\n'))return -EINVAL;
    if(cancelled(control))return -ECANCELED;
    char url[768],auth[2100];size_t base=strlen(credentials->server);
    while(base&&credentials->server[base-1]=='/')--base;
    if(snprintf(url,sizeof(url),"%.*s/v1/recognition/requests/%s/audio/%s",
       (int)base,credentials->server,request_id,item_id)>=(int)sizeof(url))return -ENAMETOOLONG;
    snprintf(auth,sizeof(auth),"Authorization: Bearer %s",credentials->token);
    CURL *curl=curl_easy_init();struct curl_slist *headers=NULL;int result=-ENOMEM;
    SpeechTransfer transfer={.control=control};
    if(!curl)goto done;
    headers=curl_slist_append(headers,auth);if(!headers)goto done;
    struct curl_slist *next=curl_slist_append(headers,"Accept: audio/wav");if(!next)goto done;headers=next;
    curl_easy_setopt(curl,CURLOPT_URL,url);curl_easy_setopt(curl,CURLOPT_HTTPHEADER,headers);
    curl_easy_setopt(curl,CURLOPT_SSL_VERIFYPEER,1L);curl_easy_setopt(curl,CURLOPT_SSL_VERIFYHOST,2L);
    if(credentials->ca_file[0])curl_easy_setopt(curl,CURLOPT_CAINFO,credentials->ca_file);
    curl_easy_setopt(curl,CURLOPT_FOLLOWLOCATION,0L);curl_easy_setopt(curl,CURLOPT_PROTOCOLS_STR,"https");
    curl_easy_setopt(curl,CURLOPT_CONNECTTIMEOUT_MS,3000L);curl_easy_setopt(curl,CURLOPT_TIMEOUT_MS,20000L);
    curl_easy_setopt(curl,CURLOPT_NOSIGNAL,1L);curl_easy_setopt(curl,CURLOPT_NOPROGRESS,0L);
    curl_easy_setopt(curl,CURLOPT_XFERINFOFUNCTION,progress);curl_easy_setopt(curl,CURLOPT_XFERINFODATA,&transfer);
    curl_easy_setopt(curl,CURLOPT_WRITEFUNCTION,receive);curl_easy_setopt(curl,CURLOPT_WRITEDATA,&transfer);
    curl_easy_setopt(curl,CURLOPT_MAXFILESIZE_LARGE,(curl_off_t)REC_SPEECH_WAV_MAX);
    curl_easy_setopt(curl,CURLOPT_USERAGENT,"Luckfox-SoundMonitor/1");
    CURLcode code=curl_easy_perform(curl);long status=0;char *type=NULL;
    curl_easy_getinfo(curl,CURLINFO_RESPONSE_CODE,&status);curl_easy_getinfo(curl,CURLINFO_CONTENT_TYPE,&type);
    if(cancelled(control)){result=-ECANCELED;goto done;}
    if(transfer.overflow||code==CURLE_FILESIZE_EXCEEDED){result=-E2BIG;goto done;}
    if(code!=CURLE_OK){result=-EIO;goto done;}
    if(status!=200){result=status==401||status==403?-EACCES:status==404?-ENOENT:-EIO;goto done;}
    if(!type||strncasecmp(type,"audio/wav",9)||(type[9]&&type[9]!=';'&&type[9]!=' ')){result=-EPROTO;goto done;}
    result=rec_speech_wav_parse(transfer.data,transfer.length,out);
    if(!result){out->storage=transfer.data;transfer.data=NULL;}
done:
    if(curl)curl_easy_cleanup(curl);
    if(headers&&headers->data)rec_erase(headers->data,strlen(headers->data));
    curl_slist_free_all(headers);rec_erase(auth,sizeof(auth));
    if(transfer.data){rec_erase(transfer.data,transfer.length);free(transfer.data);}
    return result;
}
void rec_speech_audio_clear(RecSpeechAudio *audio) {
    if(!audio)return;
    if(audio->storage){rec_erase(audio->storage,audio->bytes);free(audio->storage);}
    memset(audio,0,sizeof(*audio));
}
