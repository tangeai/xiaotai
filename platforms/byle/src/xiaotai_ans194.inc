/* Included only by the SDK SSP translation unit. KWS and AI share one
 * algorithm and one consumer. Repartition only while both ADCs are stopped. */
#if ANS_MIC_NUM != 1 || ANS_REF_NUM != 1 || BYLE_MIC_FRAME_LEN != 512 || !MIC_ANS_TASK
#error Unsupported BR28 SSP layout
#endif
_Static_assert((ANS_BUF_LEN)==8192,"review SSP scratch layout");
typedef void (*x194_sink)(s16 *,unsigned);
static x194_sink sink194;
static int (*saved194)(s16 *,u16);
static unsigned busy194,feed194,live194,last194;
static int old194;
static unsigned closed194;
unsigned x194_finished(void){return __atomic_load_n(&closed194,__ATOMIC_ACQUIRE);}
static volatile struct {
    unsigned seq,rate,status,enabled,restored;
    unsigned in,ok,miss,short_read,play,play_miss,full,bad,qmax;
    unsigned runs,out,slow,peak,elapsed,clip,block,far;
    unsigned long long pre,post,ref;
} a194;
#ifdef XIAOTAI_PERF195
extern void x195_mark(unsigned event);
unsigned x195_seq(void){return a194.seq;}
#else
#define x195_mark(event) ((void)0)
#endif
#ifdef XIAOTAI_ECHO208
#include "xiaotai_echo208.h"
static echo208_t echo208;
static unsigned last_pass208;
#endif
#ifdef XIAOTAI_195D2
#include "xiaotai_quality195d2.inc"
#endif
static unsigned far194;
static unsigned last_ref194;
/* Compare slow changes in reference, mic and processed power at lags
 * 0..96 ms. Only keep sums, no speech or per-frame serial output. */
enum { X194_LAGS=7 };
static struct {
    unsigned n,y[2],yy[2],x[X194_LAGS],xx[X194_LAGS],xy[2][X194_LAGS];
    u8 hist[X194_LAGS];
} corr194;
static unsigned output_power194;
#ifdef XIAOTAI_ECHO208
#include "xiaotai_ssp208.inc"
#endif
static unsigned log194(unsigned e)
{
    unsigned v=0;
    while(e){v++;e>>=1;}
    return v;
}
static void x194_envelope(unsigned ref,unsigned before,unsigned after,int collect)
{
    for(int i=X194_LAGS-1;i>0;i--)corr194.hist[i]=corr194.hist[i-1];
    corr194.hist[0]=log194(ref);
    if(!collect || corr194.n>=60000)return;
    unsigned a=log194(before),b=log194(after);
    corr194.y[0]+=a;corr194.y[1]+=b;
    corr194.yy[0]+=a*a;corr194.yy[1]+=b*b;
    for(unsigned i=0;i<X194_LAGS;i++){
        unsigned v=corr194.hist[i];
        corr194.x[i]+=v;corr194.xx[i]+=v*v;
        corr194.xy[0][i]+=v*a;corr194.xy[1][i]+=v*b;
    }
    corr194.n++;
}
typedef unsigned long long x194_u64;
static x194_u64 root194(x194_u64 x)
{
    x194_u64 r=0;
    for(x194_u64 b=1ULL<<62;b;b>>=2){
        if(x>=r+b){x-=r+b;r=(r>>1)+b;}else r>>=1;
    }
    return r;
}
/* Only called on the stable, closed snapshot. -1 means insufficient
 * variation. A constant mute has no defined correlation. */
static int x194_corr(unsigned side,unsigned *lag)
{
    x194_u64 n=corr194.n,y=corr194.y[side];
    x194_u64 sy=root194(n*corr194.yy[side]-y*y);
    int peak=-1;
    if(n<32 || !sy)return -1;
    for(unsigned i=0;i<X194_LAGS;i++){
        x194_u64 x=corr194.x[i],sx=root194(n*corr194.xx[i]-x*x);
        if(!sx)continue;
        x194_u64 z=n*corr194.xy[side][i];
        int r=z>x*y?(int)(((z-x*y)*1000)/(sx*sy)):0;
        if(r>peak){peak=r>1000?1000:r;*lag=i*16;}
    }
    return peak;
}
static int x194_lock(unsigned *word)
{
    return !__atomic_exchange_n(word,1U,__ATOMIC_ACQUIRE);
}
static void x194_unlock(unsigned *word)
{
    __atomic_store_n(word,0U,__ATOMIC_RELEASE);
}
static int x194_wait(unsigned *word)
{
    for(unsigned i=0;i<50;i++){
        if(x194_lock(word))return 1;
        os_time_dly(1);
    }
    return 0;
}
unsigned x194_take(unsigned available,unsigned wanted)
{
    return available>=wanted?wanted:0;
}
void x194_write(unsigned now)
{
    __atomic_store_n(&last194,now,__ATOMIC_RELAXED);
}
/* Sum squared Q11 amplitudes over exactly 16 ms. Keep the hot loop
 * in 32 bits, accumulating 64-bit totals only once per block. */
static unsigned x194_power(const s16 *p)
{
    unsigned e=0;
    for(unsigned i=0;i<256;i++){int v=p[i]>>4;e+=(unsigned)(v*v);}
    return e;
}
static int x194_output(s16 *p,u16 len)
{
    if(!p || len!=512 || !sink194){a194.bad++;return 0;}
#ifndef XIAOTAI_195D1
    x195_mark(1);
#endif
#ifdef XIAOTAI_WX200
    if(q195_enhance())phone200_output(p);
#endif
    if(far194){
        output_power194=x194_power(p);
        a194.post+=output_power194;
        a194.far++;
        far194=0;
    }
#ifdef XIAOTAI_195D2
    q195_block(1,p,0);
#endif
#ifdef XIAOTAI_ECHO208
    /* Keep X194E/C comparable to 207. Filter after measuring ansA. */
    if(echo208.enabled && echo208_output(&echo208,p) && echo208.phase)
        __atomic_store_n(&last_pass208,(unsigned)jiffies_msec(),__ATOMIC_RELEASE);
#endif
    a194.out++;
    sink194(p,len);
#ifndef XIAOTAI_195D1
    x195_mark(2);
#endif
    return len;
}
/* Only the 193D1 control task formats these samples. Active snapshots
 * can straddle a frame. Use the stopped snapshot for energy ratios. */
int x194_format(char *line,unsigned size,unsigned now,unsigned part)
{
    if(!a194.seq)return 0;
    if(part==0)return snprintf(line,size,
        "[X194R] %u %u %u %u %u:%u %u:%u:%u:%u %u:%u\n",
        now,a194.seq,a194.status,a194.rate,a194.enabled,a194.restored,
        a194.in,a194.ok,a194.miss,a194.short_read,a194.play,a194.play_miss);
    if(part==1)return snprintf(line,size,
        "[X194T] %u %u %u:%u:%u:%u:%u %u:%u:%u:%u\n",
        now,a194.seq,a194.runs,a194.out,a194.elapsed,a194.peak,a194.slow,
        a194.qmax,a194.full,a194.bad,a194.clip);
    if(part==3){
        if(a194.status!=2)return 0;
        unsigned x=0,y=0;
        int m=x194_corr(0,&x),p=x194_corr(1,&y);
        return snprintf(line,size,"[X194C] %u %u %u %d:%u %d:%u\n",
                        now,a194.seq,corr194.n,m,x,p,y);
    }
    unsigned n=a194.far,div=n?n:1;
    return snprintf(line,size,"[X194E] %u %u %u %u:%u:%u\n",
        now,a194.seq,n,(unsigned)(a194.ref/div),(unsigned)(a194.pre/div),
        (unsigned)(a194.post/div));
}
/* Consumer gate also surrounds the ordinary KWS ans_run. No wait inside
 * the ISR. Control owns the gate only at the ADC handoff. */
int x194_open(unsigned rate,x194_sink sink)
{
    if(!x194_wait(&busy194)){a194.status=11;return -1;}
    if(sink194){x194_unlock(&busy194);return -1;}
    memset(&corr194,0,sizeof(corr194));
    unsigned seq=a194.seq+1;
    memset((void *)&a194,0,sizeof(a194));a194.seq=seq;a194.rate=rate;
    a194.restored=9;
    int rc=-2;
    if((rate!=16000 && rate!=48000) || !sink)goto fail;
    rc=-3;
    if(memdiag_ans_live!=1 || !gByle_ans_ctl.ssp_mode || !gByle_ans_ctl.ans_r_buf ||
       !gByle_ans_ctl.ans_out || !gByle_ans_ctl.mic_in || !gByle_ans_ctl.aec_p)goto fail;
    old194=memdiag_read_aec();
    if(old194!=0 && old194!=1)goto fail;
    audio_dac_read_reset();
    int target=1;
#ifdef XIAOTAI_195D2
    target=q195next==2U;
#ifdef XIAOTAI_WX196
    if(x195_is_wechat())target=next196>=3;
#endif
#endif
    if(old194!=target)memdiag_ans_enable(target);
    int actual=memdiag_read_aec();
    if(actual!=target){
        memdiag_ans_enable(old194);rc=-4;goto fail;
    }
    a194.enabled=(unsigned)actual;
#ifdef XIAOTAI_195D2
    q195_reset(old194,actual);
#ifdef XIAOTAI_WX199
    phone199_open();
#ifdef XIAOTAI_ECHO208
    ssp208_open();
#endif
#endif
#endif
    /* Reserve the end for a planar 512+512 block. At 48 kHz the second
     * plane initially holds 1536 bytes and is decimated in place. */
    cbuf_init(&gByle_ans_ctl.ans_rx_cbuffer,gByle_ans_ctl.ans_r_buf,
              (ANS_BUF_LEN)-(rate==16000?1024:2048));
    saved194=gByle_ans_ctl.ans_out;
    sink194=sink;
    gByle_ans_ctl.ans_out=x194_output;
    __atomic_store_n(&last194,0U,__ATOMIC_RELAXED);
    last_ref194=0;
    a194.status=1;
    __atomic_store_n(&live194,1U,__ATOMIC_RELEASE);
    x194_unlock(&busy194);
    return 0;
fail:
    a194.status=(unsigned)(-rc+10);
    x194_unlock(&busy194);
    return rc;
}
static void x194_restore(void)
{
    gByle_ans_ctl.ans_out=saved194;sink194=NULL;
    cbuf_init(&gByle_ans_ctl.ans_rx_cbuffer,gByle_ans_ctl.ans_r_buf,ANS_BUF_LEN);
#ifdef XIAOTAI_195D2
    q195_check(1);
#ifdef XIAOTAI_WX199
    phone199_close();
#ifdef XIAOTAI_ECHO208
    ssp208_close();
#endif
#endif
    if(q195d.finish!=old194)memdiag_ans_enable(old194);
#else
    if(!old194)memdiag_ans_enable(0);
#endif
    a194.restored=(unsigned)memdiag_read_aec();
#ifdef XIAOTAI_ECHO208
    last_aec208=(int)a194.restored;
#endif
    audio_dac_read_reset();
    a194.status=a194.restored==(unsigned)old194?2:23;
#if defined(XIAOTAI_195D2) && defined(XIAOTAI_195D2_COMPARE)
    if(a194.status==2 && a194.out && q195d.m[2][0].frames)
        q195next=(q195next+1U)%3U;
#endif
#if defined(XIAOTAI_WX196) && !defined(XIAOTAI_WX197)
    if(wx196.round && a194.status==2 && a194.out && q195d.m[2][0].frames &&
       !q195d.mismatch && q195d.checks)next196=wx196.round%4U+1U;
#endif
    __atomic_store_n(&closed194,a194.seq,__ATOMIC_RELEASE);
}
void x194_close(void)
{
    if(!__atomic_exchange_n(&live194,0U,__ATOMIC_ACQ_REL))return;
    /* ADC unregistered first. Never destroy a live algorithm or free
     * memory borrowed by the consumer on a timeout. */
    if(!x194_wait(&feed194)){a194.status=21;return;}
    if(!x194_wait(&busy194)){a194.status=22;x194_unlock(&feed194);return;}
    if(sink194)x194_restore();
    x194_unlock(&busy194);x194_unlock(&feed194);
}
void x194_feed(s16 *pcm,int len)
{
    if(!x194_lock(&feed194))return;
    if(!__atomic_load_n(&live194,__ATOMIC_ACQUIRE))goto done;
    if(!pcm || len!=512){a194.bad++;goto done;}
    a194.in++;
    unsigned last=__atomic_load_n(&last194,__ATOMIC_RELAXED);
    unsigned stamp=(unsigned)jiffies_msec();
    unsigned play=last && stamp-last<100U;
    unsigned bytes=a194.rate==16000?512:1536;
    unsigned cap=(ANS_BUF_LEN)-512-bytes;
    s16 *block=(s16 *)(gByle_ans_ctl.ans_r_buf+cap);
    s16 *r=block+256;
    int got=audio_dac_read(0,r,bytes,1);
    a194.play+=play;
    if(got==(int)bytes){
        a194.ok++;
        if(bytes==1536)for(unsigned i=0;i<256;i++)r[i]=r[3*i];
    }else{
        a194.miss++;a194.play_miss+=play;
#ifdef XIAOTAI_WX200
#ifdef XIAOTAI_VOICE204
        if(!voice204_missing(stamp,last,got))voice204.idle++;
        else {
            voice204.unsafe++;
            __atomic_store_n(&invalid200,a194.miss,__ATOMIC_RELEASE);
        }
#else
        __atomic_store_n(&invalid200,a194.miss,__ATOMIC_RELEASE);
#endif
#endif
        if(got)a194.short_read++;
        memset(r,0,512);
    }
    cbuffer_t *q=&gByle_ans_ctl.ans_rx_cbuffer;
    unsigned queued=cbuf_get_data_len(q);
    if(queued+1024>cap){a194.full++;goto done;}
    memcpy(block,pcm,512);
    if(cbuf_write(q,block,1024)!=1024){a194.bad++;goto done;}
    if(queued/1024+1>a194.qmax)a194.qmax=queued/1024+1;
    os_sem_post(&gByle_ans_ctl.ans_sem);
done:
    x194_unlock(&feed194);
}
/* Invoked only from byle_ans, never run a second instance. */
static int x194_worker(void)
{
    if(!sink194)return 0;
    if(!__atomic_load_n(&live194,__ATOMIC_ACQUIRE)){
        /* A delayed wake after a stop timeout must never route KWS
         * samples through the AI layout. Drop stale data before resume. */
        if(x194_lock(&feed194)){
            x194_restore();
            x194_unlock(&feed194);
        }
        return 1;
    }
    cbuffer_t *q=&gByle_ans_ctl.ans_rx_cbuffer;
    s16 *mic=gByle_ans_ctl.mic_in,*ref=gByle_ans_ctl.aec_p;
    if(cbuf_get_data_len(q)<1024)return 1;
    unsigned t=(unsigned)jiffies_msec();
    if(cbuf_read(q,mic,1024)!=1024){a194.bad++;return 1;}
    memcpy(ref,mic+256,512);
    unsigned e=x194_power(ref);
    /* Discard the first 320 ms of each continuous reference segment.
     * Activity is not proof that the user is silent. */
    if(t-last_ref194>160U)a194.block=0;
    if(e>=16384U){last_ref194=t;a194.block++;}
    far194=e>=16384U && a194.block>20;
    unsigned before=far194?x194_power(mic):0;
    for(unsigned i=0;i<256;i++)if(mic[i]>=32000 || mic[i]<=-32000){a194.clip++;break;}
    unsigned prev=a194.out,far=a194.far;
#ifdef XIAOTAI_195D2
    if(!(a194.runs&63U)){
        q195_check(0);
#ifdef XIAOTAI_ECHO208
        if(echo208.enabled && phone199_read()!=AEC_MODE_ASR)ssp208.mode_bad++;
#endif
    }
#ifdef XIAOTAI_WX196
    if(wx196.round)wx196.ref=e>=16384U;
#endif
    q195_block(0,mic,t);
#ifdef XIAOTAI_ECHO208
    if(echo208.enabled){
        unsigned last=__atomic_load_n(&last194,__ATOMIC_RELAXED);
        /* A write racing this block can be one clock sample newer. */
        unsigned playing=last && (int32_t)(t-last)<48;
        echo208_input(&echo208,mic,ref,t,playing,playing && !e,voice201.floor);
    }
#endif
#ifdef XIAOTAI_WX200
#ifdef XIAOTAI_WX201
    voice201.ref=e;
#endif
    if(q195_enhance())phone200_input(mic,e>=4096U,0,t);
#endif
#endif
    a194.runs++;
    x195_mark(0);
#if defined(XIAOTAI_195D2) && defined(XIAOTAI_195D2_COMPARE)
    /* Route 1 forwards the untouched MIC block via the same sink. */
    if(q195d.mode==1U)x194_output(mic,512);
    else
#elif defined(XIAOTAI_WX196)
    if(wx196.round==1U)x194_output(mic,512);
    else
#endif
        ansA_run(mic,ref);
    x195_mark(3);
    if(a194.out==prev)a194.bad++;
    if(a194.far!=far){a194.pre+=before;a194.ref+=e;}
    x194_envelope(e,before,output_power194,a194.far!=far);
    unsigned cost=(unsigned)jiffies_msec()-t;
    a194.elapsed+=cost;
#ifdef XIAOTAI_WX196
    if(wx196.round)x196_cost(t,cost);
#endif
    if(cost>a194.peak)a194.peak=cost;
    if(cost>=16)a194.slow++;
    return 1;
}
