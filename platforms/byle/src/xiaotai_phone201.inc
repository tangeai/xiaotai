/* SSP worker only. Operate on 16 ms blocks, with no PCM retained.
 * floor is in RMS squared units. A short minimum tracks steady noise even
 * when its absolute level prevents the 200 pause counter from arming. */
static struct {
    unsigned floor,minimum,span,ready,armed,legacy,ref,ratio,trained;
    unsigned near_run,now;
    unsigned stats[2][8];
} voice201;
static unsigned active201;
#ifdef XIAOTAI_VOICE204
#include "xiaotai_voice204.inc"
#endif
#ifdef XIAOTAI_WX203
/* Do not treat the valleys in continuous speech/music as new starts.
 * Re-arm after ten consecutive quiet 16 ms blocks. Never open raw MIC. */
static struct {unsigned quiet,open,age,power,stats[8];} level203;
static void level203_input(unsigned power,unsigned low,unsigned far)
{
    level203.power=power;
    level203.stats[0]++;
    if(far){level203.quiet=level203.open=0;return;}
#ifdef XIAOTAI_VOICE204
    /* Allow a stable fan above RMS 256. Require ten blocks near the
     * learned floor, never re-arm on loud continuous speech/music. */
    unsigned floor=voice201.floor;
    if(power<=low && power<810000U && power<=floor+floor/4U+4096U){
#else
    if(power<=low && power<65536U){
#endif
        if(level203.quiet<10 && ++level203.quiet==10){
            level203.open=1;
            level203.stats[1]++;
        }
    }else level203.quiet=0;
    if(level203.open)level203.stats[2]++;
}
#endif
#ifdef XIAOTAI_WX202
#include "xiaotai_phone202.inc"
#endif
static void phone201_reset(void)
{
    memset(&voice201,0,sizeof(voice201));
#ifdef XIAOTAI_WX203
    memset(&level203,0,sizeof(level203));
    level203.open=1;
#endif
#ifdef XIAOTAI_WX202
    memset(&lead202,0,sizeof(lead202));
    __atomic_store_n(&confirmed202,0,__ATOMIC_RELEASE);
#endif
    voice201.minimum=~0U;
    __atomic_store_n(&active201,0,__ATOMIC_RELEASE);
}
int phone201_active(unsigned now)
{
    unsigned at=__atomic_load_n(&active201,__ATOMIC_ACQUIRE);
    return at && (unsigned)(now-(at-1))<64;
}
static unsigned background201(unsigned power)
{
    /* Bound training during sustained speech. Fast decay, slow rise. */
    unsigned sample=power<1024?1024:power>810000?810000:power;
    if(!voice201.ready){voice201.floor=sample;voice201.ready=1;}
    if(sample<voice201.minimum)voice201.minimum=sample;
    if(sample<voice201.floor)voice201.floor-=(voice201.floor-sample)/4;
    if(++voice201.span>=12){
        if(voice201.minimum>voice201.floor)
            voice201.floor+=(voice201.minimum-voice201.floor)/2;
        voice201.span=0;
        voice201.minimum=~0U;
    }
    return voice201.floor;
}
/* For double talk only consider an already audible AEC output when
 * mic power exceeds a learned far-end leakage envelope. Never mix dry
 * audio. No enhancement during the far-end tail or missing reference. */
static void phone201_near(unsigned power,unsigned ref,unsigned missing)
{
    unsigned *p=voice201.stats[1];
#ifdef XIAOTAI_WX202
    unsigned prior=lead202.prev_ref;
    lead202.prev_ref=missing?0:ref;
#endif
    if(missing || ref<16384){
        voice201.near_run=0;
        if(missing)voice201.trained=0;
        return;
    }
    p[0]++;
    unsigned ratio=power/(ref>>8);
    if(ratio>512)ratio=512;
    if(!voice201.trained)voice201.ratio=ratio;
    if(voice201.trained<12){
        if(ratio<voice201.ratio)voice201.ratio=ratio;
        voice201.trained++;
        voice201.near_run=0;
        return;
    }
#ifdef XIAOTAI_WX202
    /* Require reference continuity. A suddenly fading far end can
     * inflate the ratio even when only the room echo is present. */
    unsigned *e=lead202.stats[1];
    if(prior<16384 || prior/4>ref){voice201.near_run=0;e[3]++;return;}
    unsigned threshold=voice201.ratio*5/2+8;
    if(threshold<32)threshold=32;
    if(voice200.hot && ratio>threshold && power>=384*384){
        if(ratio<=voice201.ratio*4+16 || ratio<=64 || power<512*512)e[4]++;
#else
    unsigned threshold=voice201.ratio*4+16;
    if(threshold<64)threshold=64;
    if(voice200.hot && ratio>threshold && power>=512*512){
#endif
        if(voice201.near_run<64)voice201.near_run++;
        if(voice201.near_run==2)p[1]++;
    }else{
        voice201.near_run=0;
        voice201.ratio=(15*voice201.ratio+ratio+8)/16;
    }
    p[6]=voice201.ratio;
}
static void phone200_input(s16 *mic,unsigned far,unsigned missing,unsigned now)
{
    unsigned bad=__atomic_load_n(&invalid200,__ATOMIC_ACQUIRE);
    if(bad!=observed200){missing=1;observed200=bad;}
    unsigned peak,power=phone200_energy(mic,&peak);
    unsigned *a=voice200.count[0],*p=voice201.stats[0];
    voice201.now=now;
    if(far || missing)voice200.quiet=0;
    else if(voice200.quiet<64)voice200.quiet++;
    if(missing)a[6]++;
    if(power<65536){if(voice201.legacy<8)voice201.legacy++;}
    else {if(voice201.legacy>=8)p[0]++;voice201.legacy=0;}
    unsigned floor=voice201.floor;
    if(!far && !missing){
        floor=background201(power);
#ifdef XIAOTAI_VOICE204
        voice204_floor(floor);
#endif
    }
    unsigned high=floor*5/2+14400, low=floor*7/4+8100;
    if(!voice201.ready){high=65536;low=40000;}
    p[1]=floor;if(floor>p[2])p[2]=floor;
    voice200.hot=power>=high;
    if(voice200.hot)a[7]++;
    phone201_near(power,far?voice201.ref:0,missing);
#ifdef XIAOTAI_WX202
#ifdef XIAOTAI_WX203
    level203_input(power,low,far || missing);
#endif
    lead202_input(mic,power,peak,floor,now);
#endif
    if(power<=low){
        if(voice200.pause<64)voice200.pause++;
        if(voice200.pause>=5)voice201.armed=1;
    }else if(voice200.hot){
        if(voice201.armed){
            a[0]++;voice200.age=0;
            voice200.eligible=voice200.quiet>=20;
#ifdef XIAOTAI_WX203
            if(voice200.eligible && !level203.open)level203.stats[3]++;
            voice200.eligible=voice200.eligible && level203.open;
            level203.open=0;
#endif
            a[voice200.eligible?1:2]++;
            if(power<65536)p[3]++;
            if(floor>=65536)p[4]++;
            if(far)p[5]++;
#ifdef XIAOTAI_VOICE204
            if(voice204.wechat)
#endif
                __atomic_store_n(&onset200,now+1,__ATOMIC_RELEASE);
        }
        voice200.pause=0;voice201.armed=0;
    }else if(!voice201.armed && voice200.pause)voice200.pause--;
    if(voice200.eligible && (far || missing)){voice200.eligible=0;a[3]++;}
    if(voice200.age>=12){voice200.eligible=0;return;}
    if(voice200.eligible && voice200.hot && peak<15000 && voice200.age<6){
#ifdef XIAOTAI_WX203
        phone200_gain(mic,(6-voice200.age)*12);
#else
        phone200_gain(mic,(6-voice200.age)*32);
#endif
        a[4]++;
    }
}
static void phone200_output(s16 *out)
{
    unsigned peak,e=phone200_energy(out,&peak);
    unsigned *p=voice201.stats[1];
#ifdef XIAOTAI_WX202
#ifdef XIAOTAI_WX203
    if(voice200.quiet>=20 && level203.power>=65536){
        level203.stats[4]++;
        if(e<level203.power/16){
            level203.stats[5]++;
            if(++level203.age>level203.stats[6]){
                level203.stats[6]=level203.age;
                level203.stats[7]=voice201.now;
            }
        }else level203.age=0;
    }else level203.age=0;
#endif
    lead202_output(out,e,peak);
#endif
    if(voice200.hot && e>=128*128 && (voice200.quiet>=20 || voice201.near_run>=2)){
        p[5]++;
#ifdef XIAOTAI_VOICE204
        if(voice204.wechat)
#endif
            __atomic_store_n(&active201,voice201.now+1,__ATOMIC_RELEASE);
    }
    if(voice201.near_run==1)p[7]++;
    if(voice201.near_run>=2){
        p[2]++;
        if(e<4096)p[3]++;
#ifdef XIAOTAI_WX202
        if(e<96*96)lead202.stats[1][5]++;
        else if(e>=640*640 || peak>=16000)lead202.stats[1][6]++;
        else if(voice201.near_run>10)lead202.stats[1][7]++;
#ifdef XIAOTAI_ECHO208
        else if(echo208.enabled)echo208.blocked_gain++;
#endif
        else {
            phone200_gain(out,56); /* +1.7 dB maximum, processed output only */
#else
        if(voice201.near_run<=10 && e>=128*128 && e<512*512 && peak<16000){
            phone200_gain(out,72); /* at most +2.2 dB on processed voice */
#endif
            p[4]++;
        }
    }
    if(voice200.age>=12)return;
    unsigned *a=voice200.count[1+voice200.age/4];
    unsigned off=voice200.eligible?0:4;
    a[off]++;
    if(voice200.hot)a[off+1]++;
    if(voice200.hot && e<4096)a[off+2]++;
    if(voice200.eligible && voice200.hot && e && e<512*512 && peak<10000){
#ifdef XIAOTAI_WX203
        phone200_gain(out,(12-voice200.age)*8);
#else
        phone200_gain(out,(12-voice200.age)*24);
#endif
        voice200.count[0][5]++;
        e=phone200_energy(out,&peak);
    }
    if(voice200.hot && e<4096)a[off+3]++;
    if(voice200.hot && !e)voice201.stats[0][6]++;
    if(voice200.hot && e<4096 && !voice200.eligible)voice201.stats[0][7]++;
    voice200.age++;
    if(voice200.age==12)voice200.eligible=0;
}
