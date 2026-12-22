/* One SSP worker. Keep the original 16 kHz / 256 sample cadence.
 * No raw mix into the uplink. The reference always enters ansA unmodified.
 * Track rising energy even while far speech vetoes the optional boost. */
static struct {
    unsigned count[4][8];
    unsigned pause,quiet,age,eligible,hot;
} voice200;
static unsigned onset200,invalid200,observed200;
#ifdef XIAOTAI_WX201
static void phone201_reset(void);
#endif
static void phone200_reset(void)
{
#ifdef XIAOTAI_WX201
    phone201_reset();
#endif
    memset(&voice200,0,sizeof(voice200));
    voice200.age=16;observed200=0;
    __atomic_store_n(&onset200,0,__ATOMIC_RELEASE);
    __atomic_store_n(&invalid200,0,__ATOMIC_RELEASE);
}
int phone200_recent(unsigned now)
{
    unsigned at=__atomic_load_n(&onset200,__ATOMIC_ACQUIRE);
#ifdef XIAOTAI_WX202
    return at && (unsigned)(now-(at-1))<96;
#else
    return at && (unsigned)(now-(at-1))<176;
#endif
}
/* Sum of scaled squares approximates RMS squared for exactly 256 samples. */
static unsigned phone200_energy(const s16 *buf,unsigned *peak)
{
    unsigned sum=0,max=0;
    for(unsigned i=0;i<256;i++){
        int x=buf[i],y=x>>4;
        unsigned a=x<0?-x:x;
        if(a>max)max=a;
        sum+=(unsigned)(y*y);
    }
    *peak=max;
    return sum;
}
/* Ramp both ends of every protected block. Headroom is tested against
 * the entire block. Unity samples remain bit exact. */
static void phone200_gain(s16 *p,unsigned gain)
{
    for(int i=0;i<256;i++){
        int edge=i<32?i:i>223?255-i:32;
        p[i]=(s16)(p[i]+(p[i]*(int)gain*edge)/8192);
    }
}
#ifdef XIAOTAI_WX201
#include "xiaotai_phone201.inc"
#else
static void phone200_input(s16 *mic,unsigned far,unsigned missing,unsigned now)
{
    unsigned bad=__atomic_load_n(&invalid200,__ATOMIC_ACQUIRE);
    if(bad!=observed200){missing=1;observed200=bad;}
    unsigned peak,power=phone200_energy(mic,&peak);
    unsigned *a=voice200.count[0];
    voice200.hot=power>=256U*256;
    if(far || missing)voice200.quiet=0;
    else if(voice200.quiet<64)voice200.quiet++;
    if(missing)a[6]++;
    if(voice200.hot)a[7]++;
    if(voice200.hot && voice200.pause>=8){
        a[0]++;
        voice200.age=0;
        voice200.eligible=voice200.quiet>=20;
        a[voice200.eligible?1:2]++;
        __atomic_store_n(&onset200,now+1,__ATOMIC_RELEASE);
    }
    if(voice200.hot)voice200.pause=0;
    else if(voice200.pause<64)voice200.pause++;
    if(voice200.eligible && (far || missing)){voice200.eligible=0;a[3]++;}
    if(voice200.age>=12){voice200.eligible=0;return;}
    if(voice200.eligible && voice200.hot && peak<14000 && voice200.age<6){
        /* Up to +6 dB before denoising, fading to unity over 96 ms. */
        phone200_gain(mic,(6-voice200.age)*42);
        a[4]++;
    }
}
static void phone200_output(s16 *out)
{
    if(voice200.age>=12)return;
    unsigned peak,e=phone200_energy(out,&peak);
    unsigned *a=voice200.count[1+voice200.age/4];
    unsigned off=voice200.eligible?0:4;
    a[off]++;
    if(voice200.hot)a[off+1]++;
    if(voice200.hot && e<4096)a[off+2]++;
    if(voice200.eligible && voice200.hot && e && e<512U*512 && peak<10000){
        /* Only the already echo-cancelled output can reach the wire. */
        phone200_gain(out,(12-voice200.age)*32);
        voice200.count[0][5]++;
        e=phone200_energy(out,&peak);
    }
    if(voice200.hot && e<4096)a[off+3]++;
    voice200.age++;
    if(voice200.age==12)voice200.eligible=0;
}
#endif
