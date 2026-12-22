/* Diagnostic build 196. No PCM storage. ADC starts after x194_open and
 * both workers have exited before the control task reads the summary. */
#if !defined(XIAOTAI_WECHAT_ANS) || defined(XIAOTAI_195D2_COMPARE)
#error 196 requires fixed AI and WeChat routing
#endif
extern int x195_is_wechat(void);
#ifdef XIAOTAI_WX197
static const unsigned next196=4;
#else
static unsigned next196=1;
#endif
typedef struct {unsigned run,max,starts,longest_at;} low196;
typedef struct {unsigned n,last,max,at,bins[5];} gap196;
static struct {
    unsigned round,start;
    /* byle_ans */
    unsigned ref,hot,near[2],lost[2],peak_at,peak_cost,peak_stop;
    low196 low,cut;
    /* xiaotai_mic */
    low196 wire;
    gap196 gap[4];
    unsigned armed,due,stamp,resync,waited,late,failed,slow_call,call_max;
} wx196;
static unsigned stopping196;
unsigned x196_round(void)
{
    return __atomic_load_n(&live194,__ATOMIC_ACQUIRE)?wx196.round:0;
}
static void x196_begin(void)
{
    /* 4 is the original WX AEC-on format, 3 is always AI. */
    static const unsigned mode[]={3,5,6,4,7};
    memset(&wx196,0,sizeof(wx196));
    __atomic_store_n(&stopping196,0,__ATOMIC_RELEASE);
    wx196.round=x195_is_wechat()?next196:0;
    wx196.start=(unsigned)jiffies_msec();
    q195d.mode=mode[wx196.round];
}
/* Keep the route (and all ansA parameters) independent of pacing. */
unsigned x196_paced(void)
{
#ifdef XIAOTAI_PACE206
    return __atomic_load_n(&live194,__ATOMIC_ACQUIRE) &&
        (wx196.round==4 || (!wx196.round && q195d.mode==3));
#else
    return x196_round()==4;
#endif
}
void x196_stop(void)
{
    if(x196_paced() || x196_round())__atomic_store_n(&stopping196,1,__ATOMIC_RELEASE);
}
static void x196_cost(unsigned start,unsigned elapsed)
{
    if(elapsed<=wx196.peak_cost)return;
    wx196.peak_cost=elapsed;
    wx196.peak_at=start-wx196.start;
    wx196.peak_stop=__atomic_load_n(&stopping196,__ATOMIC_ACQUIRE);
}
static void x196_low(low196 *p,unsigned low)
{
    if(!low){p->run=0;return;}
    if(!p->run++)p->starts++;
    if(p->run>p->max){
        p->max=p->run;
        p->longest_at=(unsigned)jiffies_msec()-wx196.start;
    }
}
/* Activity proxy, not VAD. A loud MIC block followed by a quiet processed
 * block may also be a cancelled echo or the algorithm's group delay. */
static void x196_signal(unsigned stage,q195_energy e)
{
    if(!stage){
        wx196.hot=e>=256ULL*256*256;
        if(wx196.hot)wx196.near[wx196.ref]++;
        return;
    }
    unsigned low=e<256ULL*64*64;
    if(wx196.hot && low)wx196.lost[wx196.ref]++;
    x196_low(&wx196.low,low);
    x196_low(&wx196.cut,low && wx196.hot);
}
static void x196_gap(unsigned side,unsigned tick)
{
    gap196 *g=wx196.gap+side;
    if(g->n++){
        unsigned dt=tick-g->last;
        g->bins[dt<15?0:dt<=25?1:dt<35?2:dt<60?3:4]++;
        if(dt>g->max){g->max=dt;g->at=(unsigned)jiffies_msec()-wx196.start;}
    }
    g->last=tick;
}
/* Only the capture task waits. All normal admission/mute/expiry checks run
 * again after this bounded wait. The media clock advances by samples, while
 * the wall deadline can rebase after an externally imposed long stall. */
unsigned x196_prepare(unsigned read,unsigned ready)
{
    unsigned route=x196_round();
#ifdef XIAOTAI_PACE206
    if(x196_paced())route=4;
#endif
    if(!route)return read;
    x196_gap(0,read);
    x196_gap(1,ready);
    if(route!=4)return read;
    if(!wx196.armed){
        wx196.armed=1;
        /* Leave one tick of headroom, then stay on the same tick phase. */
        wx196.due=ready+10U+(10U-ready%10U)%10U;
        wx196.stamp=read;
    }else{
        wx196.stamp+=20;
        wx196.due+=20;
    }
    int delta=(int)(wx196.due-ready);
    if(delta < -20 || delta>30){
        wx196.due=ready;
#ifdef XIAOTAI_PACE206
        /* Do not compress a long acquisition outage or rewind on a burst. */
        if((int)(read-wx196.stamp)>20)wx196.stamp=read;
#endif
        wx196.resync++;
    }else if(delta>0){
        for(unsigned i=0;i<3 && (int)(wx196.due-(unsigned)jiffies_msec())>2;i++){
            if(__atomic_load_n(&stopping196,__ATOMIC_ACQUIRE))break;
            os_time_dly(1);
        }
        wx196.waited+=(unsigned)jiffies_msec()-ready;
    }
    if((int)((unsigned)jiffies_msec()-wx196.due)>5)wx196.late++;
    return wx196.stamp;
}
void x196_sent(unsigned enter,unsigned done,unsigned stamp,int rc)
{
    if(!x196_paced() && !x196_round())return;
    unsigned cost=done-enter;
    if(cost>wx196.call_max)wx196.call_max=cost;
    if(cost>=10)wx196.slow_call++;
    if(rc<0){wx196.failed++;return;}
    x196_gap(2,enter);
    x196_gap(3,stamp);
}
/* Control task only. These are session counter deltas between the first
 * and last successful samples. Never merge two transport generations. */
static struct {
    unsigned seq,gen,n,first,last,base[5],delta[5],peak[3],changed;
} net196;
void x196_net(unsigned at,unsigned gen,const unsigned *v,unsigned pending_drop)
{
    if(!x196_round() || !gen)return;
    if(net196.seq!=a194.seq){
        memset(&net196,0,sizeof(net196));
        net196.seq=a194.seq;
        net196.gen=gen;
        net196.first=at;
    }
    if(net196.gen!=gen){net196.changed=1;return;}
    unsigned counters[]={v[20],v[21],v[22],v[27],pending_drop};
    unsigned queue[]={v[26],v[29],v[30]};
    for(unsigned i=0;i<5;i++){
        if(!net196.n)net196.base[i]=counters[i];
        net196.delta[i]=counters[i]-net196.base[i];
    }
    for(unsigned i=0;i<3;i++)if(queue[i]>net196.peak[i])net196.peak[i]=queue[i];
    net196.last=at;net196.n++;
}
int x196_format(char *line,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(!seq || seq!=a194.seq || seq!=x194_finished() || a194.status!=2 ||
       seq!=q195d.seq)return 0;
    if(!wx196.round){
#ifdef XIAOTAI_PACE206
        if(q195d.mode!=3 || part<2 || part>6)return 0;
#else
        return 0;
#endif
    }
    if(part==0)return snprintf(line,cap,
        "[X196R] %u %u %u %u %u %u %u:%u:%u %u:%u\n",
        now,seq,wx196.round,next196,q195d.mode,q195d.m[2][0].frames,
        wx196.peak_cost,wx196.peak_at,wx196.peak_stop,q195d.checks,q195d.mismatch);
    if(part==1)return snprintf(line,cap,
        "[X196L] %u %u %u:%u %u:%u %u:%u:%u %u:%u:%u %u:%u:%u\n",
        now,seq,wx196.near[0],wx196.lost[0],wx196.near[1],wx196.lost[1],
        wx196.low.starts,wx196.low.max,wx196.low.longest_at,
        wx196.cut.starts,wx196.cut.max,wx196.cut.longest_at,
        wx196.wire.starts,wx196.wire.max,wx196.wire.longest_at);
    if(part>=2 && part<=5){
        const gap196 *g=wx196.gap+part-2;
        return snprintf(line,cap,"[X196G] %u %u %u %u %u %u %u:%u:%u:%u:%u\n",
            now,seq,part-2,g->n,g->max,g->at,g->bins[0],g->bins[1],g->bins[2],g->bins[3],g->bins[4]);
    }
    if(part==6)return snprintf(line,cap,"[X196P] %u %u %u:%u:%u %u:%u:%u\n",
        now,seq,wx196.waited,wx196.late,wx196.resync,wx196.failed,wx196.slow_call,wx196.call_max);
    if(part!=7)return 0;
    if(net196.seq!=seq || net196.changed || net196.n<2)
        return snprintf(line,cap,"[X196N] %u %u NA\n",now,seq);
    return snprintf(line,cap,"[X196N] %u %u %u %u %u:%u:%u:%u:%u %u:%u:%u\n",
        now,seq,net196.n,net196.last-net196.first,
        net196.delta[0],net196.delta[1],net196.delta[2],net196.delta[3],net196.delta[4],
        net196.peak[0],net196.peak[1],net196.peak[2]);
}
