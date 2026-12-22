/* 197WX. One capture producer, one RTC audio owner, one UART consumer.
 * Publication between cores uses the existing ordered SRAM primitives.
 * No packet bodies, addresses, allocations or log calls on the hot path. */
#if !defined(XIAOTAI_WX196) || (XIAOTAI_DIAG_PROFILE < 197 || XIAOTAI_DIAG_PROFILE > 209)
#error WX197 requires the 196 paced capture profile
#endif
enum { T197_SEND,T197_FRESH,T197_UDP,T197_BUF,T197_PATH,T197_TIME,
       T197_WAKE,T197_UART,T197_COST,T197_REPAIR,T197_NACK,T197_EVICT,T197_ROWS };
static xbb_word tx197[T197_ROWS][8] XBB_STORAGE;
static xbb_word posted197 XBB_STORAGE,armed197 XBB_STORAGE,ready197 XBB_STORAGE;
static OS_SEM sem197;
static unsigned seen197,postpoll197,origin197;
static unsigned in197,attempt197,begin197,at197[4],last197[3],uart197;
static void max197(xbb_word *p,unsigned n){if(n>xbb_load(p))xbb_store(p,n);}
static void gap197(unsigned k,unsigned now)
{
    xbb_word *g=tx197[k];
    if(xbb_load(g)){
        unsigned dt=now-last197[k-1];
        if(dt>xbb_load(g+1)){
            xbb_store(g+1,dt);
            xbb_store(g+2,now-origin197);
        }
        x7_inc(g+3+(dt<15?0:dt<=25?1:dt<35?2:dt<60?3:4));
    }
    last197[k-1]=now;
    x7_inc(g);
}
static void x7_audio(unsigned id);
static int owner197(void);
#ifdef XIAOTAI_WX198
#include "xiaotai_tx198.inc"
#endif
static void reset197(void)
{
#ifdef XIAOTAI_WX198
    reset198();
#endif
    for(unsigned i=0;i<T197_ROWS;i++)
        for(unsigned j=0;j<8;j++)xbb_store(&tx197[i][j],0);
    in197=postpoll197=0;
    origin197=XBB_CLOCK();
    seen197=xbb_load(&posted197);
}
static int owner197(void)
{
    unsigned owner=xbb_load(&x7_owner);
    return owner && xbb_load(dq196) && xbb_load(&x4_active) && owner==X7_SELF();
}
/* The capture task signals only after returning from send. A level counter
 * closes the check-to-pend race. A late post is harmless (one extra scan).
 * Never pend under a socket/core lock, inside a callback, or in the ISR. */
void br28_wx197_ready(void)
{
    if(!xbb_load(&x4_active) || !xbb_load(dq196))return;
    xbb_word *w=tx197[T197_WAKE];
    xbb_store(&posted197,xbb_load(&posted197)+1);
    x7_inc(w);
    if(xbb_load(&armed197)){
        if(os_sem_post(&sem197))x7_inc(w+2);
        else x7_inc(w+1);
    }
}
int br28_wx197_wait(void)
{
    if(!owner197() || xbb_load(&x7_phase)!=5 || !postpoll197)return -1;
    postpoll197=0;
    xbb_word *w=tx197[T197_WAKE];
    if(!xbb_load(&ready197)){x7_inc(w+7);return -1;}
    xbb_store(&armed197,1);
    int early=seen197!=xbb_load(&posted197);
    int rc=early?0:os_sem_pend(&sem197,1);
    xbb_store(&armed197,0);
    int changed=seen197!=xbb_load(&posted197);
    x7_inc(w+(early?3:rc?4:changed?5:6));
    /* Rescan once, then let RTC drain local media even on timeout. */
    return 1;
}
void br28_tx197_begin(unsigned attempt,unsigned reason,unsigned queued,
                      unsigned pending,unsigned depth)
{
    /* A muted peer may deliver no downlink yet. Bind at the first actual
     * audio TX in that case. RX can still correct the owner as before. */
    unsigned id=xbb_load(&x4_active);
    if(id && xbb_load(dq196) && !xbb_load(&x7_owner))x7_audio(id);
    if(!owner197())return;
    begin197=XBB_CLOCK();
    attempt197=attempt;
    in197=1;
    xbb_word *p=tx197[T197_SEND],*r=tx197[T197_REPAIR];
    max197(p+5,queued);max197(p+6,pending);max197(p+7,depth);
    if(attempt){
        x7_inc(r+(reason<=4?reason:5));
        max197(r+6,attempt);
    }else if(reason)x7_inc(r+7);
}
void br28_tx197_end(int rc)
{
    if(!owner197() || !in197)return;
    unsigned now=XBB_CLOCK();
    in197=0;
    xbb_word *p=tx197[T197_SEND];
    x7_inc(p+(rc==-4096?2:rc?3:attempt197?1:0));
    max197(p+4,now-begin197);
    if(!rc && !attempt197)gap197(T197_FRESH,now);
}
/* Called from the datagram branch of lwip_sendmsg only, after netconn_send. */
void br28_udp197(int err)
{
#ifdef XIAOTAI_WX201
    if(owner197() && path201){x7_inc(tx201[1]+(err?5:4));return;}
#endif
    if(!owner197() || !in197)return;
    x7_inc(tx197[T197_PATH]+(err?2:attempt197?1:0));
#ifdef XIAOTAI_WX199
    if(!err)udp199();
#endif
    if(!err && !attempt197){
        unsigned now=XBB_CLOCK();
#ifdef XIAOTAI_WX198
        udp198(now);
#endif
        gap197(T197_UDP,now);
    }
}
static void time197(unsigned k,unsigned start)
{
    if(!in197 || k<8 || k>11)return;
    unsigned j=k-8;
    unsigned now=XBB_CLOCK();
    if(start){at197[j]=now;return;}
    unsigned dt=now-at197[j];
    xbb_word *p=tx197[T197_TIME]+2*j;
    max197(p,dt);
    if(dt>=10)x7_inc(p+1);
    p=tx197[T197_COST]+2*j;
    x7_inc(p);xbb_store(p+1,xbb_load(p+1)+dt);
}
void br28_sendmsg197(int result)
{
    if(result<0 && owner197() && in197)x7_inc(tx197[T197_PATH]+7);
}
static void wifi197(unsigned kind,unsigned n)
{
    if(!xbb_load(dq196))return;
    if(kind==5 || kind==6){
        if(!owner197() || !in197)return;
        x7_inc(tx197[T197_PATH]+(kind==6?6:!n?5:attempt197?4:3));
        if(kind==5 && n && !attempt197)gap197(T197_BUF,XBB_CLOCK());
        return;
    }
    /* UART metrics cover all traffic while the call is active. A chunk
     * may span datagrams. Completion does not prove RF delivery. */
#ifdef XIAOTAI_WX199
    wifi199(kind,n);
#endif
    xbb_word *u=tx197[T197_UART];
    if(kind==1){
        x7_inc(u);xbb_store(u+1,xbb_load(u+1)+n);
    }else if(kind==2 && n)x7_inc(u+2);
    else if(kind==4 && n)x7_inc(u+3);
    else if(kind==0 && n)x7_inc(u+4);
    else if(kind==9){
        max197(u+5,n);
        if(n>=4096)x7_inc(u+6);
        uart197=XBB_CLOCK();
    }else if(kind==10 && uart197 && (int)(uart197-origin197)>=0)max197(u+7,XBB_CLOCK()-uart197);
}
void br28_history197(unsigned event,unsigned value)
{
    if(!owner197())return;
    xbb_word *n=tx197[T197_NACK],*e=tx197[T197_EVICT];
    if(event<5){
        x7_inc(n+event);
        if(event<2){
            if(!value || value>0x7fffffffU)x7_inc(n+7);
            else max197(n+5+event,value);
        }
    }else if(event==5){
        x7_inc(e);
        if(value)x7_inc(e+1);
    }else if(event==6){
        x7_inc(e+2+(value<40?0:value<60?1:value<100?2:value<200?3:4));
    }else if(event==7)x7_inc(e+7);
}
int br28_format197(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=T197_ROWS)return 0;
    xbb_word *p=tx197[part];
    return snprintf(s,cap,"[X197] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
