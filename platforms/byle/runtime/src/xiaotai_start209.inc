/* From accepted wake to the first complete PCM write. No allocation,
 * formatting or RTOS lock in lwIP, UART, or media callbacks. */
extern const char *os_current_task(void);
typedef struct {
    void *pcb;
    unsigned phase,begin,est,syn,other,fast,first,last,port,edge[2][5];
} tcp209_t;
static struct {
    unsigned gen,at,stamp[X9_N],uart[2][X9_U];
    const char *task;
    tcp209_t tcp[4];
    unsigned count,overflow,unmatched;
} trace209;
static unsigned phase209, next209, lost209;
static unsigned x209_phase(void){return __atomic_load_n(&phase209,__ATOMIC_ACQUIRE);}
static void x209_begin(unsigned gen)
{
    __atomic_store_n(&phase209,0,__ATOMIC_RELEASE);
    if(__atomic_load_n(&next209,__ATOMIC_ACQUIRE))lost209++;
    __atomic_store_n(&next209,0,__ATOMIC_RELEASE);
    memset(&trace209,0,sizeof trace209);
    trace209.gen=gen;
    trace209.task=os_current_task();
    trace209.at=rtos_get_time();
    __atomic_store_n(&phase209,1,__ATOMIC_RELEASE);
}
static unsigned x209_now(void){return rtos_get_time()-trace209.at+1U;}
static void x209_done(unsigned gen)
{
    if(!x209_phase() || trace209.gen!=gen)return;
    __atomic_store_n(&phase209,0,__ATOMIC_RELEASE);
    __atomic_store_n(&next209,1,__ATOMIC_RELEASE);
}
void x209_mark(unsigned k)
{
    if(!x209_phase() || k>=X9_N || trace209.stamp[k])return;
    trace209.stamp[k]=x209_now();
    if(k==X9_WHIP)__atomic_store_n(&phase209,2,__ATOMIC_RELEASE);
    if(k==X9_DAC)x209_done(trace209.gen);
}
void x209_http(unsigned k)
{
    if(x209_phase()==1 && !trace209.stamp[k] && trace209.task==os_current_task())x209_mark(k);
}
/* The standalone SDK exposes only the application WHIP boundaries. */
void x209_uart(unsigned k,unsigned n)
{
    unsigned p=x209_phase();
    if(p && k<X9_U)trace209.uart[p-1][k]+=n;
}
/* Raw PCB is only a transient lookup key, never printed. lwIP serializes
 * these four callbacks under its own core lock. Newest match wins on reuse. */
void br28_209_tcp(unsigned kind,void *pcb,int rc)
{
    unsigned p=x209_phase();
    if(!p || (kind && rc))return;
    unsigned i=trace209.count;
    if(!kind){
        if(i>=4){trace209.overflow++;return;}
        trace209.tcp[i]=(tcp209_t){.pcb=pcb,.phase=p,.begin=x209_now(),.port=(unsigned)rc};
        __atomic_store_n(&trace209.count,i+1,__ATOMIC_RELEASE);
        return;
    }
    while(i){
        tcp209_t *t=&trace209.tcp[--i];
        if(t->pcb!=pcb)continue;
        if(kind==2)t->est=x209_now();
        else if(kind==3)t->fast++;
        else {
            if(t->est)t->other++;else t->syn++;
            t->last=x209_now();
            if(!t->first)t->first=t->last;
        }
        return;
    }
    trace209.unmatched++;
}
/* Match the host-visible network edges by local TCP port. Never retain
 * payload, addresses, peer names or port numbers in diagnostic output. */
static unsigned be209(const unsigned char *p){return ((unsigned)p[0]<<8)|p[1];}
void x209_ip(const unsigned char *h,unsigned n,unsigned rx)
{
    if(!x209_phase() || !h || n<34 || h[0]!=0x45 || h[9]!=6 ||
       (be209(h+6)&0x3fff) || be209(h+2)<40)return;
    unsigned port=be209(h+20+2*rx), flags=h[33], hdr=20+4*(h[32]>>4);
    if(!port || hdr<40 || hdr>be209(h+2))return;
    unsigned i=__atomic_load_n(&trace209.count,__ATOMIC_ACQUIRE);
    while(i){
        tcp209_t *t=&trace209.tcp[--i];
        if(t->port!=port)continue;
        unsigned *v=t->edge[rx];
        if(flags&2){
            if(!v[0])v[0]=x209_now();
            v[1]++;
        }
        if(be209(h+2)>hdr){
            if(!v[2])v[2]=x209_now();
            v[3]++;
        }
        if(flags&4)v[4]++;
        break;
    }
}
#include "../../src/xiaotai_wire203.inc"
/* Validate the complete AA55 frame across DMA chunks. Ignore any prefix
 * that was already in transit at wake. Only examine IPv4/TCP header bytes. */
void x209_wire(const unsigned char *buf,unsigned n,int result,unsigned delta)
{
    static wire203_t w;
    static unsigned gen,used;
    static unsigned char prefix[48];
    if(!x209_phase())return;
    if(gen!=trace209.gen){gen=trace209.gen;w.phase=0;}
    if(result || delta!=1 || !n || n>125){w.phase=0;x209_uart(X9_GAP,1);return;}
    for(unsigned i=0;i<n;i++){
        if(w.phase==4)used=0;
        if(w.phase==5 && w.cmd==0xa1 && used<sizeof prefix &&
           (used<14 || (prefix[12]==8 && prefix[13]==0) ||
            (prefix[0]==0x45 && used<34)))prefix[used++]=buf[i];
        int rc=byte203(&w,buf[i]);
        if(rc==0xa1){
            x209_uart(X9_FRAME,1);
            if(used==48 && prefix[12]==8 && prefix[13]==0)x209_ip(prefix+14,34,0);
            else if(used==34)x209_ip(prefix,34,0);
        }
    }
}
int x209_pending(void){return __atomic_load_n(&next209,__ATOMIC_ACQUIRE)!=0;}
#define T209(k) ((int)trace209.stamp[X9_##k]-1)
int x209_pop(char *s,unsigned cap)
{
    unsigned i=__atomic_load_n(&next209,__ATOMIC_ACQUIRE);
    if(!i)return 0;
    unsigned g=trace209.gen;
    __atomic_store_n(&next209,i<5+2*trace209.count?i+1:0,__ATOMIC_RELEASE);
    if(i==1)return snprintf(s,cap,"[X209T] g=%u at=%u http=%d:%d:%d:%d:%d:%d:%d:%d:%d:%d lost=%u\n",
        g,trace209.at,T209(REQ),T209(LOCK),T209(DNS),T209(RES),T209(CONN),
        T209(SENT),T209(FIRST),T209(BODY),T209(CLOSE),T209(TOKEN),lost209);
    if(i==2)return snprintf(s,cap,"[X209W] g=%u whip=%d:%d:%d:%d:%d:%d:%d:%d http=%d:%d:%d:%d:%d repeat=-1\n",
        g,T209(WHIP),T209(ENTER),T209(OFFER),T209(POST),T209(SDP),T209(SET),
        T209(CONNECT),T209(RETURN),T209(HBEGIN),T209(HCONN),T209(HREADY),
        T209(HSEND),T209(HRESP));
    if(i==3)return snprintf(s,cap,"[X209M] g=%u media=%d:%d:%d:%d:%d:%d tcp=%u:%u:%u\n",
        g,T209(TRANSPORT),T209(MEDIA),T209(START),T209(ACTIVE),T209(RX),T209(DAC),
        trace209.count,trace209.overflow,trace209.unmatched);
    if(i<=5){
        unsigned *v=trace209.uart[i-4];
        return snprintf(s,cap,"[X209U] g=%u p=%u tx=%u:%u:%u:%u rx=%u:%u:%u:%u ip=%u:%u:%u wire=%u:%u\n",
            g,i-3,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7],v[8],v[9],v[10],v[11],v[12]);
    }
    if(i>5+trace209.count){
        unsigned j=i-6-trace209.count;
        unsigned *a=trace209.tcp[j].edge[0],*b=trace209.tcp[j].edge[1];
        return snprintf(s,cap,"[X209P] g=%u n=%u uart=%d:%u:%d:%u:%u ip=%d:%u:%d:%u:%u\n",
            g,j+1,(int)a[0]-1,a[1],(int)a[2]-1,a[3],a[4],
            (int)b[0]-1,b[1],(int)b[2]-1,b[3],b[4]);
    }
    tcp209_t *t=&trace209.tcp[i-6];
    return snprintf(s,cap,"[X209C] g=%u n=%u p=%u conn=%d:%d rto=%u:%u:%d:%d fast=%u\n",
        g,i-5,t->phase,(int)t->begin-1,(int)t->est-1,t->syn,t->other,
        (int)t->first-1,(int)t->last-1,t->fast);
}
#undef T209
