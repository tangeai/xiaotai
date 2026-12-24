// SPDX-License-Identifier: MIT
#include "xiaotai/listener.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <stdatomic.h>
static atomic_uint played;
static uint32_t g=103;
bool xt_stream_drained(uint32_t generation) { assert(generation==g); return true; }
void xt_stream_round_begin(uint32_t generation) { assert(generation==g); }
void xt_stream_round_end(uint32_t generation) { assert(generation==g); }
void xt_stream_interrupt(uint32_t generation) { assert(generation==g); }
int xt_stream_prompt(uint32_t generation,const int16_t *pcm,size_t count)
{
    assert(generation==g && pcm && count==4 && pcm[0]==12 && pcm[3]==48);
    played+=count;
    return 0;
}
static xt_listener_status_t status;
static void wait_sequence(unsigned sequence)
{
    int64_t until=xiaotai_time_us()+5000000;
    while (!xt_listener_read(g,&status) || status.sequence<sequence) {
        assert(xiaotai_time_us()<until);
        xiaotai_delay_ms(2);
    }
}
static void feed(unsigned first,unsigned n,int sound)
{
    int16_t pcm[320];
    for (unsigned i=0;i<320;++i) pcm[i]=sound?4000:10;
    for (unsigned i=first;i<first+n;++i) {
        xt_pcm_observation_t o={.pcm=pcm,.sequence=i,.generation=g,.pts_us=1000+20000ULL*i,
            .db=sound?-16.f:-84.f,.event=sound};
        xt_listener_observe(&o);
        if (!(i%8)) wait_sequence(i);
    }
    wait_sequence(first+n-1);
}
int main(void)
{
    assert(!xt_listener_init());
    xt_listener_config_t cfg={.generation=g,.cap_samples=320000,.revision=2,.capture=true,.cooldown=30};
    assert(!xt_listener_configure(&cfg));
    wait_sequence(0);
    feed(1,250,0);
    assert(status.preroll_ms==5000);
    feed(251,10,1);
    feed(261,510,0);
    xt_clip_t clip;
    assert(xt_listener_take(&clip));
    assert(clip.generation==g && clip.revision==2 && clip.samples==240000 && clip.request[0]);
    assert(clip.pcm[0]==10 && clip.pcm[79999]==4000);
    assert(!xt_listener_take(&(xt_clip_t){0}));
    xt_listener_release(&clip);
    assert(!clip.pcm);
    feed(790,2,0);
    assert(status.gaps==1 && status.preroll_ms==40);
    static const uint8_t wav[]={'R','I','F','F',40,0,0,0,'W','A','V','E','f','m','t',' ',
        16,0,0,0,1,0,1,0,0x40,0x1f,0,0,0x80,0x3e,0,0,2,0,16,0,'d','a','t','a',4,0,0,0,12,0,48,0};
    uint8_t *copy=xiaotai_mem_alloc(XIAOTAI_MEM_BULK,sizeof(wav));
    assert(copy);
    memcpy(copy,wav,sizeof(wav));
    assert(xt_listener_speak(g-1,copy,sizeof(wav))<0);
    assert(!xt_listener_speak(g,copy,sizeof(wav)));
    for (unsigned i=0;i<500 && !played;++i) xiaotai_delay_ms(10);
    assert(played==4);
    assert(!xt_listener_configure(&(xt_listener_config_t){0}));
    for (unsigned i=0;i<500 && !xt_listener_idle();++i) xiaotai_delay_ms(10);
    assert(xt_listener_idle());
    xt_listener_shutdown();
    puts("sound: pre-roll, confirmation, tail, clip release, gap detection, WAV playback passed");
}
