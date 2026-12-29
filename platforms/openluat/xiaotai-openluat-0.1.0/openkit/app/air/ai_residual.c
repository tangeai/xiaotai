/* Residual echo protection for ASR, after the shared Speex AEC.
 * The DAC reference is the slot which actually played, not TTS state,
 * a network callback or an estimated send time. Never hold or skip
 * capture, encode or transport. Never gate a normal conversation/recorder. */
#include "ai_residual.h"
#include "echo.h"
#include <string.h>

enum { N=320, HORIZON=11, SHORT=4, MAX_STATS=100000, Q=1024 };
static struct {
    unsigned far[HORIZON], input, residual_q, quiet, votes, hang, open, freeze;
} path;
static ai_residual_stats_t counters;
const ai_residual_stats_t *ai_residual_stats(void){return &counters;}
void ai_residual_reset_path(void){
    memset(&path,0,sizeof(path));
    path.quiet=22;
    path.residual_q=105;
}
void ai_residual_begin(void){
    memset(&counters,0,sizeof(counters));
    ai_residual_reset_path();
}
static inline unsigned larger(unsigned a,unsigned b){return a>b?a:b;}
/* A 320-point mean absolute deviation fits in a 32-bit accumulator
 * even at the two rails. Ignore microphone DC and loudspeaker bias. */
__attribute__((optimize("O3")))
static unsigned level(const int16_t *p){
    int sum=0;
    for(unsigned i=0;i<N;++i)sum+=p[i];
    const int dc=sum/N;
    unsigned total=0;
    for(unsigned i=0;i<N;++i){
        int d=p[i]-dc;
        total+=(unsigned)(d<0?-d:d);
    }
    return (total+N/2)/N;
}
void ai_residual_input(const int16_t *raw){
    path.input=level(raw);
    air_echo_probe(raw);
}
void ai_residual_process(int16_t *clean,const int16_t *render,unsigned mic_level){
    const unsigned cur=level(render);
    unsigned ref=cur;
    for(unsigned i=HORIZON-1;i>0;--i){
        unsigned v=path.far[i-1];
        path.far[i]=v;
        if(i>=SHORT)v>>=1u+(i-SHORT)/2u;
        ref=larger(ref,v);
    }
    path.far[0]=cur;
    unsigned y=level(clean);
    if(ref<15u){
        /* No audible render or tail. Pass the entire signal unchanged
         * even for quiet speakers, and estimate ambient noise slowly. */
        if(y<path.quiet*2u+10u && y<75u)path.quiet=(15u*path.quiet+y+8u)/16u;
        path.votes=path.hang=path.open=path.freeze=0;
        return;
    }
    unsigned x=path.input;
    unsigned floor=larger(mic_level>=8u?76u:48u,path.quiet*3u);
    unsigned predicted=(ref*path.residual_q+Q/2u)/Q;
    unsigned threshold=larger(floor,predicted*2u+path.quiet);
    /* A weakly cancelled block has to clear a fraction of the actual
     * DAC envelope. A convincingly recovered local talker need not. */
    if(y*2u>=x){
        /* When little energy was removed, require stronger independent
         * evidence to open, not to maintain a confirmed local syllable. */
        unsigned shift=(!path.hang&&y*8u>=x*7u)?4u:5u;
        threshold=larger(threshold,ref>>shift);
    }
    unsigned candidate=y>threshold&&y*5u>x;
    unsigned matched=0;
    if(candidate||path.hang)
        matched=y>2u*x+floor||air_echo_match(clean,x,y,ref);
    unsigned onset=candidate&&!matched;
    unsigned strong=onset&&y>2u*threshold&&y>2u*floor&&y*4u>x;
    path.votes=onset?(path.votes<2u?path.votes+1u:2u):0u;
    if(strong||path.votes>=2u)path.hang=3;
    else if(path.hang)--path.hang;
    if(path.hang||path.votes)path.freeze=9;
    else if(path.freeze)--path.freeze;
    unsigned pass=path.hang&&!matched&&y>floor/2u&&y>predicted+path.quiet;
    /* Don't teach the echo estimator a local speaker's first syllable or
     * a brief pause inside real speech. The MDF itself is always advanced. */
    if(cur>=15u&&ref>=240u&&!path.freeze){
        unsigned observed=(y>path.quiet?(y-path.quiet)*Q/ref:0u);
        if(observed>600u)observed=600u;
        unsigned old=path.residual_q;
        if(observed>=old)path.residual_q=(old*3u+observed+2u)/4u;
        else path.residual_q=(old*7u+observed+4u)/8u;
        path.residual_q=larger(path.residual_q,14u);
    }
    if(pass){
        /* Recover about 1 dB in admitted, speech-band double talk only.
         * Dry 16 kHz samples, muted audio and all non-AI paths bypass this. */
        for(unsigned j=0;j<N;++j){
            int k=((int)clean[j]*9)/8;
            clean[j]=(int16_t)(k>32767?32767:(k<-32768?-32768:k));
        }
    }
    if(counters.frames<MAX_STATS){
        ++counters.frames;
        counters.matched+=matched;
        counters.far+=cur>=15u;
        counters.tail+=cur<15u;
        if(pass){
            ++counters.near;
            counters.opens+=!path.open;
            counters.uplink+=level(clean);
        }else ++counters.suppressed;
        counters.before+=x;
        counters.after+=y;
        counters.reference+=ref;
        if(y>counters.max_level)counters.max_level=y;
    }
    /* A silence block at the original timestamp avoids ASR recovery of
     * faint TTS, and lets an already playing reply finish. Do not pause
     * the mic or the echo canceller, including during the PA tail. */
    if(!pass)memset(clean,0,N*sizeof(*clean));
    path.open=pass;
}
