/* 195D2. Same ADC, DAC, worker and wire format for every route.
 * No sample retention. The worker owns rows 0/1, the capture task 2/3.
 * Read the closed snapshot only after both producers have quiesced. */
#if !defined(XIAOTAI_195D1) || !defined(XIAOTAI_PERF195)
#error 195D2 needs the clock-only 195D1 profile
#endif
extern s16 alaw2linear(u8);
typedef unsigned long long q195_energy;
typedef struct {
    q195_energy sum;
    unsigned frames,peak,clip,silent;
} q195_stat;
static struct {
    q195_stat m[4][3]; /* MIC, route output, pre-encode PCM, A-law decoded */
    q195_energy error;
    unsigned seq,mode,quiet,active,checks,mismatch;
    int prior,start,finish;
} q195d;
#ifdef XIAOTAI_195D2_COMPARE
static unsigned q195next; /* zero-based, changes only at successful close */
#else
enum { q195next = 2U }; /* always ansA with AEC */
#endif
#ifdef XIAOTAI_WX196
#include "xiaotai_wx196.inc"
#ifdef XIAOTAI_WX199
#include "xiaotai_phone199.inc"
#ifdef XIAOTAI_WX200
#include "xiaotai_phone200.inc"
static int q195_enhance(void)
{
#ifdef XIAOTAI_VOICE204
    return voice204_enabled(q195d.mode,wx196.round);
#else
    return wx196.round==4;
#endif
}
#ifdef XIAOTAI_VOICE204
void x204_gain(unsigned configured,unsigned actual)
{
    voice204.gain=configured;
    voice204.adc=actual;
}
void x204_resume(unsigned muted)
{
    voice204.resumes++;
    voice204.muted+=!!muted;
}
int x204_format(char *s,unsigned cap,unsigned now,unsigned seq)
{
    if(seq!=a194.seq || seq!=x194_finished() || !q195_enhance())return 0;
    unsigned *b=voice204.floor_bins;
    return snprintf(s,cap,"[X204A] %u %u %u %u:%u %u:%u %u:%u %u:%u:%u:%u:%u\n",
        now,seq,q195d.mode,voice204.gain,voice204.adc,voice204.idle,voice204.unsafe,
        voice204.resumes,voice204.muted,b[0],b[1],b[2],b[3],b[4]);
}
#endif
#ifdef XIAOTAI_WX201
#ifdef XIAOTAI_WX202
#ifdef XIAOTAI_WX203
int phone203_format(char *s,unsigned cap,unsigned now,unsigned seq)
{
    if(seq!=a194.seq || seq!=x194_finished() || !q195_enhance())return 0;
    unsigned *p=level203.stats;
    return snprintf(s,cap,"[X203A] %u %u 0 %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7]);
}
#endif
int phone202_format(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=a194.seq || seq!=x194_finished() || !q195_enhance() || part>=2)return 0;
    unsigned *p=lead202.stats[part];
    return snprintf(s,cap,"[X202A] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7]);
}
#endif
int phone201_format(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=a194.seq || seq!=x194_finished() || !q195_enhance() || part>=2)return 0;
    unsigned *p=voice201.stats[part];
    return snprintf(s,cap,"[X201A] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7]);
}
#endif
int phone200_format(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=a194.seq || seq!=x194_finished() || !q195_enhance() || part>=4)return 0;
    unsigned *p=voice200.count[part];
    return snprintf(s,cap,"[X200A] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,p[0],p[1],p[2],p[3],p[4],p[5],p[6],p[7]);
}
#endif
#endif
#endif
unsigned x195q_mode(void){return q195d.mode;}
static void q195_reset(int prior,int readback)
{
    memset(&q195d,0,sizeof(q195d));
    q195d.seq=a194.seq;q195d.mode=q195next+1U;
#ifdef XIAOTAI_WECHAT_ANS
    extern int x195_is_wechat(void);
#ifdef XIAOTAI_WX196
    x196_begin();
#ifdef XIAOTAI_WX200
    phone200_reset();
#ifdef XIAOTAI_VOICE204
    memset(&voice204,0,sizeof(voice204));
    voice204.wechat=wx196.round==4;
#endif
#endif
#else
    if(x195_is_wechat())q195d.mode=4U;
#endif
#endif
    q195d.prior=prior;q195d.start=readback;q195d.finish=-1;
}
static void q195_check(int closing)
{
    int v=memdiag_read_aec();
    if(closing)q195d.finish=v;
    q195d.checks++;
    if(v!=q195d.start)q195d.mismatch++;
}
static unsigned q195_quiet(unsigned now)
{
    unsigned last=__atomic_load_n(&last194,__ATOMIC_RELAXED);
    return !last || now-last>=400U;
}
static void q195_add(unsigned stage,unsigned n,unsigned peak,unsigned clip,
                     q195_energy sum,unsigned quiet,unsigned active)
{
    for(unsigned j=0;j<3;j++){
        if((j==1 && !quiet) || (j==2 && !(quiet && active)))continue;
        q195_stat *p=&q195d.m[stage][j];
        p->frames++;p->sum+=sum;p->clip+=clip;
        if(peak>p->peak)p->peak=peak;
        if(sum<(q195_energy)n*64*64)p->silent++;
    }
}
static unsigned q195_loud(unsigned n,unsigned peak,q195_energy sum)
{
    /* Energy proxy, never a VAD or a send gate. */
    return peak>=512U && sum>=(q195_energy)n*128*128;
}
static void q195_block(unsigned stage,const s16 *p,unsigned now)
{
    unsigned peak=0,clip=0;
    q195_energy sum=0;
    for(unsigned i=0;i<256;i++){
        int x=p[i];unsigned a=x<0?(unsigned)-x:(unsigned)x;
        sum+=(unsigned)(x*x);clip+=a>=32000U;
        if(a>peak)peak=a;
    }
    if(!stage){
        q195d.quiet=q195_quiet(now);
        q195d.active=q195_loud(256,peak,sum);
    }
    /* Classify both sides by the input block, including a muted output. */
#ifdef XIAOTAI_WX196
    if(wx196.round)x196_signal(stage,sum);
#ifdef XIAOTAI_WX199
    phone199_signal(stage,sum);
#endif
#endif
    q195_add(stage,256,peak,clip,sum,q195d.quiet,q195d.active);
}
#ifndef XIAOTAI_LEAN205
/* The capture owner still owns both buffers after synchronous submission.
 * The wire probe models the local decoder only, not network delivery. */
void x195q_tx(const s16 *pcm,const u8 *wire,unsigned n)
{
    if(!__atomic_load_n(&live194,__ATOMIC_ACQUIRE))return;
    if(n!=(q195d.mode>=4U?160U:320U))return;
    unsigned quiet=q195_quiet((unsigned)jiffies_msec());
    unsigned peak=0,clip=0,decoded_peak=0,decoded_clip=0;
    q195_energy sum=0,decoded=0,err=0;
    for(unsigned i=0;i<n;i++){
        int x=pcm[i],y=alaw2linear(wire[i]);
        unsigned a=x<0?(unsigned)-x:(unsigned)x,b=y<0?(unsigned)-y:(unsigned)y;
        unsigned diff=(unsigned)(x-y);
        sum+=(unsigned)(x*x);decoded+=(unsigned)(y*y);
        err+=diff*diff; /* unsigned square fits up to 65535^2 */
        clip+=a>=32000U;decoded_clip+=b>=32000U;
        if(a>peak)peak=a;
        if(b>decoded_peak)decoded_peak=b;
    }
    unsigned active=q195_loud(n,peak,sum);
#ifdef XIAOTAI_WX196
    if(wx196.round)x196_low(&wx196.wire,sum<(q195_energy)n*64*64);
#endif
    q195d.error+=err;
    q195_add(2,n,peak,clip,sum,quiet,active);
    q195_add(3,n,decoded_peak,decoded_clip,decoded,quiet,active);
}
#endif
int x195q_format(char *line,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(!seq || seq!=q195d.seq || seq!=a194.seq || a194.status!=2 ||
       seq!=x194_finished() || part>12)return 0;
    if(!part)return snprintf(line,cap,
        "[X195M] %u %u %u %d:%d:%d %u:%u %u:%u\n",now,seq,q195d.mode,
        q195d.prior,q195d.start,q195d.finish,q195d.checks,q195d.mismatch,
        (unsigned)(q195d.error>>32),(unsigned)q195d.error);
    unsigned stage=(part-1)/3,bin=(part-1)%3;
    const q195_stat *p=&q195d.m[stage][bin];
    return snprintf(line,cap,"[X195Q] %u %u %u %u %u %u %u %u %u:%u\n",
        now,seq,stage,bin,p->frames,p->peak,p->clip,p->silent,
        (unsigned)(p->sum>>32),(unsigned)p->sum);
}
