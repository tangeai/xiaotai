/* Air780EHV: one AEC for all conversational paths, 16 kHz mono endpoints.
 * OpenLuat LuatOS components/voip/src/luat_voip_aec.c synchronous DSP path.
 * See third_party/luat_speexdsp/SOURCE.json and NOTICES.txt.
 * The app gets the completed DAC slot paired with the ADC slot from xt_pcm_read_pair.
 * Never use the network arrival time, the software write cursor, or an extra FIFO. */
#include "echo.h"
#include <speex/speex_echo.h>
#include <stddef.h>
#include <string.h>

enum { HZ=16000, FRAME=320, TAIL_MS=120, PARTS=TAIL_MS/20, BANK_BYTES=68*1024 };
static uint8_t bank[BANK_BYTES] __attribute__((aligned(8)));
static int16_t clean[FRAME];
static int16_t narrow_mic[FRAME/2],narrow_dac[FRAME/2];
static unsigned narrow,ai_voice;
static int16_t probe_diff[67];
enum { FIR_KEEP=48 };
static int16_t near_window[FIR_KEEP+FRAME],far_window[FIR_KEEP+FRAME];
/* 50-tap linear-phase 3.45 kHz lowpass, 16 kHz input, Q15 coefficients
 * mirrored around sample 24.5. Reject aliasing before decimation. At
 * 4 kHz response is below -50 dB. The two paths share exactly the
 * same 1.5 ms bulk delay relative to a simple pair average.
 * Sum(abs(half))=29744. 29744*65536+16384 fits signed int32_t. */
static const int16_t half[25]={33,15,-35,-42,34,88,-8,-149,-68,199,210,-191,-412,67,635,230,-800,-749,789,1552,-397,-2840,-989,6166,13046};
__attribute__((optimize("O3")))
static void decimate(const int16_t *src,int16_t *buffer,int16_t *dst){
    memcpy(buffer+FIR_KEEP,src,FRAME*sizeof(*src));
    for(unsigned i=0;i<FRAME/2;i++){
        const int16_t *a=buffer+2u*i;
        int32_t sum=0;
        for(unsigned k=0;k<25;k++)sum+=((int)a[k]+a[49u-k])*half[k];
        sum=(sum+16384)>>15;
        if(sum>32767)sum=32767;
        if(sum< -32768)sum= -32768;
        dst[i]=(int16_t)sum;
    }
    memcpy(buffer,buffer+FRAME,FIR_KEEP*sizeof(*buffer));
}
static SpeexEchoState *filter;
static unsigned used,creating,tail,failed,paired;
/* ADC and DAC are synchronous but loudspeaker, filters and I2S add a bulk
 * delay. Locate the first strong path in short, bounded slices. Confirm on
 * a disjoint set of whitened samples before realigning the single MDF.
 * No second cancellation stage, and no near-end voice activity gate. */
enum { SLICES=5, LOOKBACK=FRAME*SLICES };
static int16_t history[LOOKBACK+FRAME+1];
static unsigned offset,slice,locked;
uint32_t air_echo_delay(void){return offset;}
/* Separate entry lets the release ELF verify reference lifetime across
 * owner changes, even when all consumers are in this translation unit. */
__attribute__((noinline))
const int16_t *air_echo_reference(void){
    return filter&&locked&&(paired||tail)?history+LOOKBACK+1-offset:NULL;
}
static unsigned correlation(const int16_t *near,const int16_t *far,int start){
    int32_t dot=0;
    uint32_t x=0,y=0;
    for(int i=start;i<FRAME;i+=10){
        /* Symmetric rounding avoids the -1 bias of a signed arithmetic
         * right shift on quiet samples. A two-sample difference keeps
         * correlation in the speaker band without a DC component. */
        int a=(near[i]-near[i-2])/8;
        int b=(far[i]-far[i-2])/32;
        dot+=a*b;x+=(unsigned)(a*a);y+=(unsigned)(b*b);
    }
    if(x<900||y<240)return 0;
    /* At most 32 samples, |a| <= 8191, |b| <= 2047. Keep dot
     * signed and divide by the scaled denominator to avoid p<<8 overflow. */
    uint64_t p=(uint64_t)((int64_t)dot*dot);
    uint64_t denom=(uint64_t)x*y;
    if(p*4u<denom)return 0;
    return (unsigned)(p/(denom>>8));
}
static const int16_t *align_ref(const int16_t *mic,const int16_t *render){
    memmove(history,history+FRAME,(LOOKBACK+1)*sizeof(*history));
    int16_t *base=history+LOOKBACK+1;
    memcpy(base,render,FRAME*sizeof(*render));
    if(!locked){
        unsigned start=slice*FRAME;
        unsigned best=0,lag=0;
        slice=(slice+1u)%SLICES;
        for(unsigned k=start;k<start+FRAME;k++){
            unsigned score=correlation(mic,base-k,3);
            if(score>best){best=score;lag=k;}
        }
        if(best>=100 && correlation(mic,base-lag,8)>=74 &&
           correlation(mic,base-lag,5)>=64 && correlation(mic,base-lag,10)>=64){
            offset=lag>48?lag-24:0;
            if(offset)speex_echo_state_reset(filter);
            locked=1;
        }
    }
    return base-offset;
}


/* Speex uses several small zeroed allocations at construction. The customer
 * owns exactly one capture lease so reserve one deterministic, bounded bank.
 * No allocation, growth, SDK heap access or filesystem I/O during capture. */
void *air_dsp_alloc(int bytes){
    if(!creating||bytes<=0||(unsigned)bytes>BANK_BYTES-used){++failed;return NULL;}
    unsigned aligned=((unsigned)bytes+7u)&~7u;
    if(aligned>BANK_BYTES-used){++failed;return NULL;}
    void *p=bank+used;
    used+=aligned;
    return p;
}
void air_dsp_fault(void){++failed;}
uint32_t air_echo_bytes(void){return used;}
uint32_t air_echo_faults(void){return failed;}
int air_echo_paired(void){return (int)paired;}

void air_echo_close(void){
    /* All allocator state and FFT history belong to this bank. Drop it
     * atomically with regard to the serialized audio lease. */
    filter=NULL;creating=tail=paired=0;
    offset=slice=locked=narrow=ai_voice=0;
    memset(near_window,0,sizeof(near_window));
    memset(far_window,0,sizeof(far_window));
    memset(narrow_mic,0,sizeof(narrow_mic));
    memset(narrow_dac,0,sizeof(narrow_dac));
    memset(history,0,sizeof(history));
    memset(probe_diff,0,sizeof(probe_diff));
    if(used)memset(bank,0,used);
    memset(clean,0,sizeof(clean));
    used=0;
}
static int start_filter(unsigned g711){
    int rate=g711?HZ/2:HZ;
    air_echo_close();
    narrow=g711;
    failed=0;
    creating=1;
    filter=speex_echo_state_init(rate/50,rate*TAIL_MS/1000);
    creating=0;
    if(!filter||failed||speex_echo_ctl(filter,SPEEX_ECHO_SET_SAMPLING_RATE,&rate)){
        air_echo_close();return -41;
    }
    return 0;
}
int air_echo_reset(void){return start_filter(0);}
int air_echo_reset_g711(void){return start_filter(1);}
int air_echo_g711(void){return narrow && !ai_voice;}
int air_echo_reset_ai(void){
    int rc=start_filter(1);
    ai_voice=(rc==0);
    return rc;
}
int air_echo_ai(void){return (int)ai_voice;}

/* During AI playback use one 8 kHz MDF on the speech band. The endpoint
 * and Opus input stay at 16 kHz. No time displacement between voice-band
 * double talk and unfiltered dry capture: a centered halfband convolution
 * reflects only at block edges, with the same phase on both paths.
 * Symmetric 31-tap Blackman halfband, nonzero odd offsets Q14, center 8192.
 * Each polyphase sum fits 32 bits even for both rails. */
static const int16_t odd[8]={5133,-1506,696,-331,144,-53,14,-1};
static inline int16_t clamp16(int x){return x>32767?32767:(x<-32768?-32768:(int16_t)x);}
__attribute__((optimize("O3")))
static void ai_analysis(const int16_t *in,int16_t *work,int16_t *dest){
    int16_t *w=work+16;
    memcpy(w,in,FRAME*sizeof(*in));
    for(int i=0;i<16;i++){w[-i-1]=in[i];w[FRAME+i]=in[FRAME-1-i];}
    for(int i=0;i<FRAME/2;i++){
        const int16_t *p=w+2*i;
        int32_t y=(int32_t)p[0]*8192;
        for(int k=0;k<8;++k)y+=((int32_t)p[-2*k-1]+p[2*k+1])*odd[k];
        dest[i]=clamp16((y+8192)>>14);
    }
}
__attribute__((optimize("O3")))
static void ai_synthesis(const int16_t *in,int16_t *work,int16_t *out){
    int16_t *w=work+8;
    memcpy(w,in,FRAME/2*sizeof(*in));
    for(int i=0;i<8;i++){w[-i-1]=in[i];w[FRAME/2+i]=in[FRAME/2-1-i];}
    for(int i=0;i<FRAME/2;i++){
        int32_t y=0;
        for(int k=0;k<8;++k)y+=((int32_t)w[i-k]+w[i+k+1])*odd[k];
        out[2*i]=w[i];out[2*i+1]=clamp16((y+4096)>>13);
    }
}
void air_echo_apply(int16_t *mic,const int16_t *render){
    paired=0;
    if(!filter||!mic||!render){++failed;return;}
    unsigned peak=0;
    for(unsigned i=0;i<FRAME;i++){
        int x=render[i];
        unsigned mag=(unsigned)(x<0?-x:x);
        if(mag>peak)peak=mag;
    }
    /* Preserve ordinary near-only capture. Feed the zero reference long
     * enough to drain every stored filter partition and its overlap. */
    unsigned dry=0;
    if(peak>8u){tail=PARTS+1u+SLICES;paired=1;}
    else if(tail)--tail;
    else if(!narrow||ai_voice)return;
    else dry=1;
    if(dry){
        /* Keep the delay and passband constant across conversational gaps
         * without running the MDF on silence. Its tail has already drained. */
        decimate(mic,near_window,narrow_mic);
        for(unsigned i=0;i<FRAME/2;i++)mic[2*i]=mic[2*i+1]=narrow_mic[i];
        return;
    }
    const int16_t *far=align_ref(mic,render);
    if(ai_voice){
        ai_analysis(mic,near_window,narrow_mic);
        ai_analysis(far,far_window,narrow_dac);
        speex_echo_cancellation(filter,narrow_mic,narrow_dac,clean);
        if(!failed)ai_synthesis(clean,near_window,mic);
        return;
    }
    if(narrow){
        /* Process 160 G.711-band samples per tick using the same 120 ms
         * echo tail as wideband. No rate change at the capture boundary. */
        decimate(mic,near_window,narrow_mic);
        decimate(far,far_window,narrow_dac);
        speex_echo_cancellation(filter,narrow_mic,narrow_dac,clean);
        if(!failed)for(unsigned i=0;i<FRAME/2;i++)mic[2*i]=mic[2*i+1]=clean[i];
        return;
    }
    speex_echo_cancellation(filter,mic,far,clean);
    if(!failed)memcpy(mic,clean,sizeof(clean));
}

/* Reject similar-pitch voices less often by comparing high-passed
 * samples, not block energy alone. Explore a small neighbourhood of the
 * delay measured by the common MDF front end. Max |diff|=4095, and
 * 67 * 4095^2 fits int32. Normalized cross products need uint64. */
static inline int whiten(const int16_t *p,int i){return (p[i]-p[i-2])/16;}
void air_echo_probe(const int16_t *raw){
    for(int j=0;j<67;++j)probe_diff[j]=(int16_t)whiten(raw,52+4*j);
}
__attribute__((optimize("O3")))
int air_echo_match(const int16_t *clean,unsigned x,unsigned y,unsigned render){
    const int16_t *ref=air_echo_reference();
    if(!ref)return 0;
    /* 8 kHz WeChat video uses the causal 50-tap FIR. Account for its
     * 24-sample displacement and keep both windows in the 320-point block. */
    int delay=air_echo_g711()?24:0;
    int points=67-delay/4;
    int16_t post[67];
    int32_t before=0,after=0;
    for(int j=0;j<points;++j){
        int v=whiten(clean,52+4*j+delay);
        post[j]=(int16_t)v;
        before+=probe_diff[j]*probe_diff[j];after+=v*v;
    }
    int bulk=air_echo_delay()!=0;
    unsigned raw_match=0,post_match=0,dominant=0;
    for(int lag=bulk?16:0;lag<=(bulk?32:48);lag+=bulk?1:2){
        int32_t ra=0,rb=0,power=0;
        for(int j=0;j<points;++j){
            int r=whiten(ref,52+4*j-lag);
            ra+=r*probe_diff[j];rb+=r*post[j];power+=r*r;
        }
        if(power<64)continue;
        uint64_t raw_x=(uint64_t)((int64_t)ra*ra);
        uint64_t out_x=(uint64_t)((int64_t)rb*rb);
        uint64_t a=(uint64_t)power*before,b=(uint64_t)power*after;
        /* A loud echo in the raw signal alone does not veto speech
         * recovered by the filter. Require supporting residual evidence. */
        if(after>=64 && out_x>=(b>>4)*5u)return 1;
        if(!ai_voice){
            /* Require agreement at the same lag for a weak match. In
             * duplex conversations a nearby voice may coincidentally
             * match one of the other lags on a single 20 ms block. */
            if(before>=64 && after>=64 && raw_x>=(a>>4)*5u && out_x>=(b>>4)*3u)return 1;
            continue;
        }
        raw_match|=before>=64 && raw_x>=(a>>4)*5u;
        post_match|=after>=64 && out_x>=(b>>3);
        /* A strong independent near voice can coexist with a moderate
         * match in the unfiltered mic. Preserve it when its residual no
         * longer follows the speaker. */
        dominant|=before>=64&&raw_x>=(a>>4)*9u;
        if(raw_match&&(post_match||(y*5u>=x*3u&&(dominant||y*4u<render))))return 1;
    }
    return 0;
}
