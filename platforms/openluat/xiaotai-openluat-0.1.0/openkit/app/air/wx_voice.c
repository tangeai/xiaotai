/* Speech leveling for the Air ES8311 -> G.711 uplink, after acoustic echo
 * cancellation and before 16 to 8 kHz conversion. No heap, floating point,
 * playback changes or added block delay. Call only from the capture owner. */
#include "wx_voice.h"
#include "echo.h"
#include <string.h>
enum { BLOCK=320, ONE=256, CEILING=24000, MAX_BLOCKS=100000 };
static struct {
    int32_t dc;
    unsigned gain,hold,far_hold,level,before_aec;
    unsigned tail_peak,leak_q,age,votes,talk;
    wx_voice_stats_t st;
} speech;
static inline unsigned mag(int x){return (unsigned)(x<0 ? -x : x);}
static inline unsigned smaller(unsigned a,unsigned b){return a<b?a:b;}
/* Only the exclusive WeChat or LIVE capture owner calls this function.
 * Keep a single numeric input level, not a second copy of the mic signal.
 * Subtract the mean so a DC offset cannot resemble a cancelled echo. */
void wx_voice_before_aec(const int16_t *pcm){
    int sum=0;
    unsigned total=0;
    for(unsigned i=0;i<BLOCK;++i)sum+=pcm[i];
    const int mean=sum/BLOCK;
    for(unsigned i=0;i<BLOCK;++i)total+=mag((int)pcm[i]-mean);
    speech.before_aec=total/BLOCK;
    air_echo_probe(pcm);
}
static void reset_path(void){
    speech.tail_peak=speech.talk=speech.age=speech.votes=0;
    speech.leak_q=64;
}
/* Preserve the call counters, but never use the previous owner's or
 * pre-gap coupling, talk decision, gain or DC history on a new path. */
void wx_voice_realign(void){
    speech.dc=0;speech.gain=ONE;
    speech.hold=speech.far_hold=speech.before_aec=0;
    reset_path();
}
void wx_voice_reset(void){
    memset(&speech,0,sizeof(speech));
    speech.gain=ONE;reset_path();
}
void wx_voice_stats(wx_voice_stats_t *out){if(out)*out=speech.st;}
__attribute__((optimize("O3"),noinline))
void wx_voice_process(int16_t *pcm,const int16_t *render,unsigned level){
    const unsigned input=speech.before_aec;
    speech.before_aec=0;
    if(!pcm)return;
    if(!level){
        memset(pcm,0,BLOCK*sizeof(*pcm));
        wx_voice_realign();speech.level=0;return;
    }
    if(speech.level!=level){
        wx_voice_realign();speech.level=level;
    }
    unsigned pk=0,abs_in=0,far=0,raw_peak=0;
    int32_t dc=speech.dc;
    for(unsigned i=0;i<BLOCK;i++){
        int raw=pcm[i];
        if(mag(raw)>raw_peak)raw_peak=mag(raw);
        /* DC blocker, corner about 80 Hz at 16 kHz. Q12 avoids the
         * rounding bias of a small integer DC estimate. */
        dc+=(raw*4096-dc)>>5;
        int x=raw-(dc>>12);
        if(x>32767)x=32767;
        if(x< -32767)x= -32767;
        pcm[i]=(int16_t)x;
        unsigned a=mag(x);
        if(a>pk)pk=a;
        abs_in+=a;
        if(render)far+=mag(render[i]);
    }
    speech.dc=dc;
    unsigned avg=(abs_in+BLOCK/2)/BLOCK;
    far/=BLOCK;
    if(far>120u)speech.far_hold=4;
    else if(speech.far_hold)--speech.far_hold;
    /* Keep a quiet noise floor quiet. This is an upward expander for soft
     * speech, never a hard gate. Keep word endings over short pauses. */
    unsigned near=avg>=40u||(avg>=26u&&pk>=180u);
    if(near)speech.hold=7;
    else if(speech.hold)--speech.hold;
    unsigned max_gain=smaller(level+1u,10u)*2u*ONE;
    unsigned target=ONE;
    if(speech.hold){
        target=smaller(max_gain,2304u*ONE/(avg+1u));
        if(!near&&target>speech.gain)target=speech.gain;
    }
    /* Do not duck a talker simply because playback is active. Estimate
     * the return path only in far-dominated blocks. Keep the normal gain
     * curve for independently detected local speech (double talk).
     * Hold the decision across weak phonemes, not across matched echo. */
    unsigned protect=0,matched=0;
    if(!speech.far_hold){
        speech.tail_peak=speech.age=speech.votes=0;
        /* Carry only currently active dry speech across a far onset.
         * A stale pre-playback hangover cannot qualify the new echo. */
        speech.talk=near?7u:0u;
    }else{
        if(speech.age<50000u)++speech.age;
        unsigned ref=(speech.tail_peak*3u+2u)/4u;
        if(far>ref)ref=far;
        speech.tail_peak=ref;
        unsigned estimate=(ref*speech.leak_q+512u)>>10;
        unsigned threshold=estimate+estimate/2u+8u;
        if(threshold<28u)threshold=28u;
        if(avg>=24u)matched=air_echo_match(pcm,input,avg,ref);
        /* Preserve weak syllables once confirmed. Require a rise above
         * the learned residual to open. A continuously speaking local
         * user can also be much quieter than the DAC at far onset. */
        unsigned continuing=speech.talk&&avg*3u>=input&&
            (avg>estimate || (avg*4u>=input*3u&&speech.talk>=4u));
        unsigned candidate=near&&!matched&&(avg>threshold||continuing)&&
            (input<=3u*avg||avg>estimate*2u+28u);
        if(speech.age<=6u&&!speech.talk&&avg<ref/3u)candidate=0;
        speech.votes=candidate?smaller(3u,speech.votes+1u):0u;
        if((candidate&&continuing)||speech.votes>=2u||
            (candidate&&avg>=threshold*2u))speech.talk=7;
        else if(speech.talk)--speech.talk;
        unsigned local=speech.talk&&!matched&&(avg>estimate/2u+7u||continuing);
        if(!speech.talk&&!speech.votes&&far>=120u){
            unsigned leak=smaller(160u,((avg<<10)+ref/2u)/ref);
            speech.leak_q=(7u*speech.leak_q+leak+4u)/8u;
            if(speech.leak_q<5u)speech.leak_q=5u;
        }
        if(!local){
            protect=1;
            target=smaller(target,matched?ONE/2u:ONE);
        }
    }
    unsigned ceiling=pk?CEILING*ONE/pk:max_gain;
    unsigned start=smaller(speech.gain,ceiling);
    unsigned goal=smaller(target,ceiling);
    unsigned end;
    if(goal>=start)end=start+(goal-start+1u)/2u;
    else if(!speech.hold||speech.far_hold)end=goal;
    else end=start-(start-goal+2u)/3u;
    int step=(int)end-(int)start;
    unsigned abs_out=0,out_peak=0,clipped=0;
    for(unsigned i=0;i<BLOCK;i++){
        int gain=(int)start+step*(int)(i+1u)/BLOCK;
        int product=(int)pcm[i]*gain;
        int y=product>=0?(product+128)/256:-((-product+128)/256);
        if(y>CEILING){y=CEILING;clipped++;}
        if(y< -CEILING){y= -CEILING;clipped++;}
        pcm[i]=(int16_t)y;
        unsigned a=mag(y);
        abs_out+=a;
        if(a>out_peak)out_peak=a;
    }
    speech.gain=end;
    wx_voice_stats_t *s=&speech.st;
    if(s->blocks<MAX_BLOCKS){
        ++s->blocks;
        if(near){
            s->speech++;s->before+=avg;s->after+=(abs_out+BLOCK/2)/BLOCK;
        }
        if(speech.far_hold){
            ++s->far;
            s->matched+=matched;
            s->protected_blocks+=protect;
            if(near&&!protect){++s->mix;s->mix_in+=avg;s->mix_out+=(abs_out+BLOCK/2)/BLOCK;}
        }else if(near){
            ++s->solo;s->solo_in+=avg;s->solo_out+=(abs_out+BLOCK/2)/BLOCK;
        }
        if(target>ceiling||start==ceiling)s->limited++;
        if(end>ONE)s->boosted++;
        s->clipped+=clipped;
        if(raw_peak>s->in_peak)s->in_peak=raw_peak;
        if(out_peak>s->out_peak)s->out_peak=out_peak;
    }
}
