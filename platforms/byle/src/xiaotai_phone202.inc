/* 16 ms SSP blocks. Treat the first weak departure from the noise floor
 * provisionally, before a loud onset is confirmed. No queue or raw bypass.
 * The RTC owner only reads the timestamp of a confirmed quiet-side onset. */
static struct {
    unsigned span,blocked,stable,soft,prev_ref,stats[2][8];
} lead202;
static unsigned confirmed202;
unsigned phone202_edge(unsigned now)
{
    unsigned stamp=__atomic_load_n(&confirmed202,__ATOMIC_ACQUIRE);
    return stamp && now-(stamp-1U)<48U ? stamp : 0U;
}
static void lead202_input(s16 *mic,unsigned power,unsigned peak,unsigned floor,unsigned now)
{
    unsigned *a=lead202.stats[0];
    lead202.soft=0;
    if(voice200.quiet<20 || !voice201.armed || !voice201.ready){
        if(lead202.span)a[6]++;
        lead202.span=lead202.stable=lead202.blocked=0;
        return;
    }
    if(voice200.hot){
        if(lead202.span)a[1+lead202.span]++;
        lead202.span=lead202.blocked=lead202.stable=0;
#ifdef XIAOTAI_WX203
        if(!level203.open)return;
#endif
#ifdef XIAOTAI_VOICE204
        if(!voice204.wechat)return;
#endif
        __atomic_store_n(&confirmed202,now+1U,__ATOMIC_RELEASE);
        return;
    }
    /* A sustained elevated floor must not re-trigger indefinitely. */
    unsigned rise=power>floor*7U/5U+3600U;
    if(!rise && ++lead202.stable>=3){
        lead202.blocked=0;
        lead202.stable=3;
    }
    if(rise)lead202.stable=0;
    if(lead202.span==3){
        a[5]++;lead202.span=0;lead202.blocked=1;
    }
    if(!lead202.span){
        if(!rise || lead202.blocked)return;
        a[0]++;
    }
    lead202.span++;
    if(!rise || peak>=15000)return;
#ifdef XIAOTAI_WX203
    if(!level203.open)return;
#endif
    lead202.soft=1;
    a[1]++;
#ifdef XIAOTAI_WX203
    phone200_gain(mic,64);
#else
    phone200_gain(mic,128); /* +3.5 dB maximum, same edge ramps as 200 */
#endif
}
static void lead202_output(s16 *out,unsigned power,unsigned peak)
{
    unsigned *p=lead202.stats[1];
    if(!lead202.soft)return;
    if(!power)lead202.stats[0][7]++;
    if(power<4096)p[0]++;
    if(power && power<512U*512U && peak<10000){
#ifdef XIAOTAI_WX203
        phone200_gain(out,80);
#else
        phone200_gain(out,160);
#endif
        power=phone200_energy(out,&peak);
        p[2]++;
    }
    if(power<4096)p[1]++;
}
