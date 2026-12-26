// SPDX-License-Identifier: MIT
#include "../stream/observation.h"
#include "../sense/local.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "../sense/capture.h"
#include "../sense/speech.h"
#include <errno.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
static unsigned fail_at,attempt;
static size_t allocated;
void *__real_xiaotai_mem_calloc(xiaotai_mem_kind_t,size_t,size_t);
void *__wrap_xiaotai_mem_calloc(xiaotai_mem_kind_t kind,size_t n,size_t width)
{
    if(fail_at) {
        assert(kind==XIAOTAI_MEM_BULK);
        allocated+=n*width;
        if(++attempt==fail_at)return NULL;
    }
    return __real_xiaotai_mem_calloc(kind,n,width);
}
static void test_capture_budget(void)
{
    RecCapture capture;
    for(fail_at=1;fail_at<=REC_BUFFER_COUNT+2;fail_at++) {
        attempt=0;
        allocated=0;
        assert(rec_capture_init(&capture,REC_CAP_MAX,30000)==-ENOMEM);
        assert(attempt==fail_at && !capture.ring && !capture.preroll);
        for(unsigned i=0;i<REC_BUFFER_COUNT;i++)assert(!capture.buffers[i].pcm);
    }
    assert(allocated==4160000);
    fail_at=0;
    puts("sound: four bulk allocation failures unwind cleanly");
}
typedef xiaotai_media_local_clip_t Clip;
typedef xiaotai_media_local_options_t Options;
static uint64_t g = UINT64_C(0x100000067);
static const xiaotai_media_config_t mic = {.capture=true};
static const Options defaults = {.version=XIAOTAI_MEDIA_LOCAL_VERSION,.bytes=sizeof(Options),
    .flags=XIAOTAI_MEDIA_LOCAL_CLIPS,.max_samples=320000,.holdoff_ms=30000};
static xiaotai_media_local_status_t status;
static unsigned accepted;

static void wait_samples(void)
{
    int64_t until=xiaotai_time_us()+3000000;
    do {
        assert(xiaotai_media_get_local_status(g,&status)==XIAOTAI_MEDIA_OK);
        if (status.samples==(uint64_t)accepted*320) return;
        assert(xiaotai_time_us()<until);
        xiaotai_delay_ms(1);
    } while (1);
}
static void feed(unsigned first,unsigned n,int sound)
{
    int16_t pcm[320];
    for (unsigned i=0;i<320;++i) pcm[i]=sound?4000:10;
    for (unsigned i=first;i<first+n;++i) {
        xt_pcm_observation_t o={.pcm=pcm,.sequence=i,.generation=g,.pts_us=1000+20000ULL*i,
            .db=sound?-16.f:-84.f,.event=sound};
        xt_listener_observe(&o);
        if (!(++accepted%8)) wait_samples();
    }
    wait_samples();
}
static void test_options(void)
{
    assert(xiaotai_media_enable_local(g,&defaults)==XIAOTAI_MEDIA_STATE);
    for (unsigned i=0;i<6;i++) {
        xiaotai_media_config_t cfg=mic;
        switch(i) {
        case 0: cfg.capture=false; break;
        case 1: cfg.transmit=true; break;
        case 2: cfg.decode_audio=true; break;
        case 3: cfg.playback=true; break;
        case 4: cfg.video=XIAOTAI_VIDEO_H264; break;
        default: cfg.down_video=XIAOTAI_VIDEO_MJPEG;
        }
        xt_local_prepare(++g,&cfg);
        assert(xiaotai_media_enable_local(g,&defaults)==XIAOTAI_MEDIA_STATE);
        assert(!xt_sense_stop(0));
    }
    xt_local_prepare(++g,&mic);
    assert(xiaotai_media_enable_local(0,&defaults)==XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_enable_local(g,NULL)==XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_enable_local(g-1,&defaults)==XIAOTAI_MEDIA_STATE);
    for (unsigned i=0;i<11;i++) {
        Options opt=defaults;
        switch(i) {
        case 0: opt.version++; break;
        case 1: opt.bytes--; break;
        case 2: opt.flags=0; break;
        case 3: opt.flags|=4; break;
        case 4: opt.max_samples=31999; break;
        case 5: opt.max_samples=960001; break;
        case 6: opt.holdoff_ms=86400001; break;
        case 7: opt.threshold_ppm=10; break;
        case 8: opt.flags=XIAOTAI_MEDIA_LOCAL_SCORES; opt.threshold_ppm=1; break;
        case 9: opt.flags|=XIAOTAI_MEDIA_LOCAL_SCORES; break;
        default: opt.flags|=XIAOTAI_MEDIA_LOCAL_SCORES; opt.threshold_ppm=1000001;
        }
        assert(xiaotai_media_enable_local(g,&opt)==XIAOTAI_MEDIA_INVALID);
    }
#ifndef XT_WAKE_MODEL
    Options scores={.version=1,.bytes=sizeof(Options),.flags=XIAOTAI_MEDIA_LOCAL_SCORES,.threshold_ppm=850000};
    assert(xiaotai_media_enable_local(g,&scores)==XIAOTAI_MEDIA_UNSUPPORTED);
#endif
    attempt=0; fail_at=5;
    assert(xiaotai_media_enable_local(g,&defaults)==XIAOTAI_MEDIA_NO_MEMORY);
    fail_at=0;
    assert(!xt_local_enabled(g));
    assert(!xiaotai_media_enable_local(g,&defaults));
    assert(xt_local_enabled(g));
    assert(xiaotai_media_enable_local(g,&defaults)==XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_get_local_status(g,&status)==XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_take_local_clip(g,&(Clip){0})==XIAOTAI_MEDIA_STATE);
    xt_local_start();
    assert(xiaotai_media_get_local_status(g,NULL)==XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_take_local_clip(g,NULL)==XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_return_local_clip(g,NULL)==XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_get_local_status(g-1,&status)==XIAOTAI_MEDIA_STATE);
    assert(!status.generation);
    assert(xiaotai_media_take_local_clip(g,&(Clip){.sequence=1})==XIAOTAI_MEDIA_INVALID);
}
static Clip record_one(void)
{
    accepted=0;
    feed(1,250,0);
    assert(status.samples==80000 && !status.recording);
    feed(251,10,1);
    assert(status.recording && status.sequence==1);
    feed(261,510,0);
    assert(status.ready_clips==1 && !status.recording && status.remaining_ms==29800);
    Clip clip={0};
    assert(!xiaotai_media_take_local_clip(g,&clip));
    assert(clip.generation==g && clip.sequence==1 && clip.samples==240000 && clip.ticket);
    assert(clip.first_sample==3200 && clip.pcm[0]==10 && clip.pcm[79999]==4000);
    assert(xiaotai_media_take_local_clip(g,&(Clip){0})==XIAOTAI_MEDIA_BUSY);
    feed(790,2,0);
    assert(status.gaps==1 && status.ready_clips==0);
    return clip;
}
static void test_retirement(void)
{
    test_options();
    Clip clip=record_one();
    Clip altered=clip;
    altered.first_sample++;
    assert(xiaotai_media_return_local_clip(g,&altered)==XIAOTAI_MEDIA_STATE);
    altered=clip; altered.ticket++;
    assert(xiaotai_media_return_local_clip(g,&altered)==XIAOTAI_MEDIA_STATE);
    uint64_t retired=g;
    assert(!xt_sense_stop(3000));
    assert(xiaotai_media_take_local_clip(g,&(Clip){0})==XIAOTAI_MEDIA_STATE);
    xt_local_prepare(++g,&mic);
    assert(xiaotai_media_enable_local(g,&defaults)==XIAOTAI_MEDIA_BUSY);
    assert(clip.pcm[0]==10 && clip.pcm[79999]==4000);
    assert(xiaotai_media_return_local_clip(g,&clip)==XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_return_local_clip(retired,&clip));
    assert(!clip.pcm && !clip.ticket);
    assert(xiaotai_media_return_local_clip(retired,&clip)==XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_enable_local(g,&defaults));
    xt_local_start();
    clip=record_one();
    Clip duplicate=clip;
    assert(!xiaotai_media_return_local_clip(g,&clip));
    assert(xiaotai_media_return_local_clip(g,&duplicate)==XIAOTAI_MEDIA_STATE);
    assert(!xt_sense_stop(3000));
}

static void put32(uint8_t *p,uint32_t n)
{
    for (unsigned i=0;i<4;++i) p[i]=(uint8_t)(n>>(8u*i));
}

static void test_speech_format(const uint8_t *wav)
{
    RecSpeechAudio parsed;
    uint8_t file[48];
    memcpy(file,wav,sizeof(file));
    int16_t pcm[4];
    assert(!rec_speech_wav_parse(file,sizeof(file),&parsed) && parsed.output_samples==4);
    assert(rec_speech_pcm(&parsed,0,pcm,4)==4 && pcm[0]==12 && pcm[1]==30 && pcm[3]==48);
    assert(rec_speech_wav_parse(file,sizeof(file)-1,&parsed) && !parsed.pcm);
    put32(file+4,UINT32_MAX);
    assert(rec_speech_wav_parse(file,sizeof(file),&parsed));
    put32(file+40,UINT32_MAX);
    assert(!rec_speech_wav_parse(file,sizeof(file),&parsed) && parsed.frames==2);
    put32(file+4,2147483583u);
    assert(rec_speech_wav_parse(file,sizeof(file),&parsed));
    put32(file+40,2147483547u);
    assert(!rec_speech_wav_parse(file,sizeof(file),&parsed));
    put32(file+24,11025);
    put32(file+28,22050);
    assert(!rec_speech_wav_parse(file,sizeof(file),&parsed) && parsed.rate==11025);
    put32(file+24,7999);
    put32(file+28,15998);
    assert(rec_speech_wav_parse(file,sizeof(file),&parsed) && !parsed.pcm);
    uint8_t *big=xiaotai_mem_calloc(XIAOTAI_MEM_BULK,1,REC_SPEECH_WAV_MAX+2);
    assert(big);
    memcpy(big,wav,sizeof(file));
    put32(big+4,UINT32_MAX);
    put32(big+40,UINT32_MAX);
    /* At 8 kHz the 16 kHz conversion limit is reached before the file limit. */
    size_t edge=44+REC_SPEECH_WAV_MAX/2;
    assert(!rec_speech_wav_parse(big,edge,&parsed));
    assert(parsed.output_samples==1048576);
    assert(rec_speech_wav_parse(big,edge+2,&parsed)==-E2BIG && !parsed.pcm);
    put32(big+24,16000);
    put32(big+28,32000);
    assert(!rec_speech_wav_parse(big,REC_SPEECH_WAV_MAX,&parsed));
    assert(rec_speech_wav_parse(big,REC_SPEECH_WAV_MAX+2,&parsed) && !parsed.pcm);
    xiaotai_mem_free(big);
}

int main(void)
{
    test_capture_budget();
    test_retirement();
    static const uint8_t wav[]={'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x80,0x3e,0,0,2,0,16,0,'d','a','t','a',4,0,0,0,12,0,48,0};
    test_speech_format(wav);
    puts("sound: local options, pre-roll, tail, gap, post-stop PCM loans, WAV conversion passed");
}
