#ifndef XIAOTAI_ECHO208_H
#define XIAOTAI_ECHO208_H
#include <stdint.h>
#include <string.h>

/* One owner: 16 kHz SSP worker. No extra audio queue. Compare the mic
 * BEFORE ansA to the DAC reference, apply decisions only AFTER ansA.
 * The reference history covers one block plus 48 ms of acoustic delay. */
typedef struct {
    int16_t ref[256], mic[64];
    unsigned enabled, seen, last, trained, gain_q8, peak[3];
    unsigned run, keep, pass, phase;
    unsigned guarded, muted, tail, tail_muted, matched, openings;
    unsigned missing, bypass, longest, chain, strong, blocked_gain;
} echo208_t;

static inline void echo208_reset(echo208_t *s,unsigned ai)
{
    memset(s,0,sizeof(*s));
    s->enabled=ai;
}

/* Four-sample low pass at 4 kHz. At most 64 * 512^2 per dot product.
 * Squared normalized correlation handles either loudspeaker polarity. */
static inline int echo208_match(echo208_t *s)
{
    unsigned a=0,b=0;
    for(unsigned j=0;j<64;j++){
        int x=s->mic[j],y=s->ref[j];
        a+=x*x;b+=y*y;
    }
    if(a<64)return 0;
    for(unsigned k=0;k<=192;k++){
        int dot=0;
        const int16_t *r=s->ref+k;
        if(b>=64){
            for(unsigned j=0;j<64;j++)dot+=s->mic[j]*r[j];
            if((int64_t)dot*dot*100 >= (int64_t)a*b*36)return 1;
        }
        if(k<192)b+=r[64]*r[64]-r[0]*r[0];
    }
    return 0;
}

/* The 207 greeting supplies a protected interval for learning acoustic
 * coupling. Track mic power relative to the strongest recent reference,
 * so dips in a syllable cannot immediately look like a new speaker. */
static inline void echo208_input(echo208_t *s,const int16_t *mic,const int16_t *ref,
                                 uint32_t now,unsigned playing,unsigned missing,
                                 unsigned floor_power)
{
    s->pass=1;s->phase=0;
    if(!s->enabled)return;
    unsigned m=0,f=0;
    for(unsigned i=0;i<256;i++){
        int x=mic[i]>>4,y=ref[i]>>4;
        m+=x*x;f+=y*y;
    }
    if(missing)f=0;
    if(playing || f>=4096U){s->last=now;s->seen=1;}
    if(!s->seen || now-s->last>=192U){
        if(s->seen){
            memset(s->ref,0,sizeof(s->ref));
            memset(s->peak,0,sizeof(s->peak));
        }
        s->seen=s->run=s->keep=s->chain=0;
        return;
    }
    s->phase=playing || f>=4096U ? 1U : 2U;
    s->guarded++;
    if(s->phase==2)s->tail++;
    if(missing)s->missing++;
    memmove(s->ref,s->ref+64,192*sizeof(*s->ref));
    for(unsigned i=0;i<64;i++){
        const int16_t *x=mic+4*i,*y=ref+4*i;
        s->mic[i]=(x[0]+x[1]+x[2]+x[3])>>8;
        s->ref[192+i]=missing?0:(y[0]+y[1]+y[2]+y[3])>>8;
    }
    unsigned peak=f;
    for(unsigned i=0;i<3;i++)if(s->peak[i]>peak)peak=s->peak[i];
    s->peak[2]=s->peak[1];s->peak[1]=s->peak[0];s->peak[0]=f;
    unsigned match=peak>=4096U && echo208_match(s);
    s->matched+=match;
    /* Clip the estimate to bound products even during ADC saturation.
     * Train with reference present only; freeze during near-end speech. */
    if(peak>=65536U && !missing){
        unsigned ratio=m/(peak>>8);
        if(ratio>4096U)ratio=4096U;
        if(!s->trained)s->gain_q8=ratio;
        else if(match || s->trained<24 || (!s->keep && ratio<=s->gain_q8*2+8))
            s->gain_q8=(15*s->gain_q8+ratio+8)/16;
        if(s->trained<24)s->trained++;
    }
    unsigned threshold=floor_power*2+32768U;
    if(threshold<384U*384U)threshold=384U*384U;
    uint64_t predicted=(uint64_t)(peak>>8)*(s->gain_q8+2);
    /* Under far-end speech require sustained energy above the predicted
     * echo and low waveform similarity. A lost reference cannot by itself
     * start double talk. Allow speech to begin during the quiet tail. */
    unsigned independent=!match && m>threshold && m>predicted*3 &&
        (s->phase==2 || (!missing && s->trained>=12));
    if(independent){
        if(s->run<3)s->run++;
        s->strong++;
    }else s->run=0;
    if(s->run>=2){
        if(!s->keep)s->openings++;
        s->keep=6;
    }else if(s->keep)s->keep--;
    if(match)s->keep=0;
    s->pass=s->keep!=0;
}

static inline int echo208_output(echo208_t *s,int16_t *out)
{
    if(!s->enabled || !s->phase)return 1;
    if(s->pass){s->bypass++;s->chain=0;return 1;}
    if(++s->chain>s->longest)s->longest=s->chain;
    s->muted++;
    if(s->phase==2)s->tail_muted++;
    memset(out,0,256*sizeof(*out));
    return 0;
}
#endif
