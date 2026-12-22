#include "xiaotai_wire203.inc"
#ifdef XIAOTAI_K_PACE
#include "xiaotai_k_pace.inc"
#include "xiaotai_wx_h_wire.inc"
#endif
/* Independent writers. RTC owns 0..2,6.0..5,7. TX task owns 3..5,6.6..7 and the parser.
 * The UART tap observes the source buffer after DMA, not a module ACK. */
static xbb_word tx203[8][8] XBB_STORAGE;
static unsigned char gaps203[64];
static unsigned prev203,valid203,nack203,run203,sec203,total203;
static unsigned feedback203,healthy203,loss203;
/* A short-lived pairing between an RTC A1 before cbuf_write and its source
 * bytes at DMA completion. Ignore ambiguous CRC matches. A serial token
 * guards slot reuse, including a late completion during a call change. */
typedef struct {xbb_word token,at,done;} stamp203_t;
static stamp203_t stamp203[16] XBB_STORAGE;
static unsigned ids203[16],serial203,copy_id203;
#ifdef XIAOTAI_PACE206
#include "xiaotai_uart206.inc"
#endif
void br28_stamp203(unsigned cmd,unsigned crc)
{
    if(cmd!=161 || !owner197() || (!in197 && !path201))return;
    unsigned kind=path201?2:!!attempt197;
    unsigned slot=++serial203&15;
    stamp203_t *s=stamp203+slot;
    unsigned old=xbb_load(&s->token);
    if(old && (xbb_load(&s->done)>>16)!=(old>>16))x7_inc(tx203[6]+3+((old>>16)&3));
    xbb_store(&s->token,0);
    ids203[slot]=path201?copy_id203:id199;
    xbb_store(&s->at,XBB_CLOCK());
    xbb_store(&s->done,0);
    unsigned serial=(serial203%16383U)+1U;
    xbb_store(&s->token,(serial<<18)|(kind<<16)|crc);
    x7_inc(tx203[6]+kind);
}
static void complete203(unsigned crc,unsigned now,unsigned close)
{
    xbb_word *p=tx203[5];
    stamp203_t *hit=0;
    unsigned token=0,age=0;
    for(unsigned i=0;i<16;i++){
        stamp203_t *s=stamp203+i;
        unsigned t=xbb_load(&s->token);
        if(!t || (t&65535U)!=crc || (xbb_load(&s->done)>>16)==(t>>16))continue;
        unsigned dt=now-xbb_load(&s->at);
        if(dt>80 || t!=xbb_load(&s->token))continue;
        if(hit){x7_inc(p+6);return;}
        hit=s;token=t;age=dt;
    }
    if(!hit || token!=xbb_load(&hit->token)){x7_inc(p+7);return;}
    unsigned kind=(token>>16)&3;
    unsigned detail=0;
#ifdef XIAOTAI_PACE206
    unsigned gap=wire206.seen?bin206(now-wire206.last):5;
    detail=(gap<<8)|(wire206.prior<<11)|(wire206.action<<13);
    if(!kind)group206(0,gap,wire206.prior,wire206.action);
    wire206.prior=kind;
#endif
    xbb_store(&hit->done,(token&0xffff0000U)|detail|(age<<1)|close);
    x7_inc(p+kind);
    if(close)x7_inc(p+3+kind);
    max197(tx203[4]+7,age);
}
static void after203(unsigned id,unsigned repeat)
{
    unsigned off=repeat?4:0;
    xbb_word *p=tx203[7]+off;
    for(unsigned i=0;i<16;i++){
        unsigned slot=(serial203-i)&15;
        stamp203_t *s=stamp203+slot;
        unsigned t=xbb_load(&s->token);
        if(!t || ids203[slot]!=id || ((t>>16)&3)!=repeat)continue;
        unsigned done=xbb_load(&s->done);
        if((done>>16)!=(t>>16)){x7_inc(p+2);return;}
#ifdef XIAOTAI_PACE206
        if(!repeat)group206(1,(done>>8)&7,(done>>11)&3,(done>>13)&3);
#endif
        x7_inc(p+(done&1));
        return;
    }
    x7_inc(p+3);
}
static void reset203(void)
{
    for(unsigned i=0;i<16;i++)xbb_store(&stamp203[i].token,0);
    for(unsigned i=0;i<8;i++)for(unsigned j=0;j<8;j++)xbb_store(tx203[i]+j,0);
    valid203=run203=sec203=total203=healthy203=loss203=0;
#ifdef XIAOTAI_PACE206
    reset206();
#endif
}
static void send203(unsigned id,unsigned repair,unsigned copy)
{
    unsigned now=XBB_CLOCK(),close=valid203 && now-prev203<5U;
    prev203=now;valid203=1;
    if(copy){x7_inc(tx203[2]+6+close);return;}
    unsigned slot=id&63;
    if(!repair)gaps203[slot]=0;
    unsigned bit=repair?2:1;
    gaps203[slot]=(gaps203[slot]&~bit)|(close?bit:0);
    x7_inc(tx203[0]+(repair?4:0)+close);
}
static void feedback203_note(unsigned version,unsigned srtt,unsigned ppm,unsigned congested)
{
    feedback203=XBB_CLOCK();
    healthy203=version==1 && srtt && srtt<100 && !congested;
    loss203=healthy203 && ppm>=80000 && ppm<400000;
    x7_inc(tx203[2]+(ppm<80000?0:ppm<200000?1:ppm<400000?2:3));
    if(loss203)x7_inc(tx203[2]+4);
}
static void nack203_note(frame198 *f,unsigned id,unsigned seq)
{
    if(!seq)return;
    after203(id,seq>1);
    unsigned now=XBB_CLOCK(),sec=(now-origin197)/1000;
    unsigned flags=gaps203[id&63];
    if(seq==1){
        x7_inc(tx203[0]+2+(flags&1));
        run203=run203 && id==nack203+1U?run203+1:1;
        nack203=id;
        max197(tx203[1],run203);
        if(run203>=2)x7_inc(tx203[1]+1);
    }else if(f->seen){
        x7_inc(tx203[0]+6+((flags>>1)&1));
        if(now-f->repaired<20)x7_inc(tx203[1]+2);
    }else x7_inc(tx203[1]+3);
    if(sec!=sec203){sec203=sec;total203=0;}
    if(++total203>xbb_load(tx203[1]+4)){
        xbb_store(tx203[1]+4,total203);
        xbb_store(tx203[1]+5,sec);
    }
    if(seq==1 && now-f->at>=100)x7_inc(tx203[1]+6);
    if(seq>1 && now-f->at>=100)x7_inc(tx203[1]+7);
}
void br28_wire203(const unsigned char *buf,unsigned n,int result,unsigned delta)
{
    static wire203_t w;
    static unsigned session,last,seen;
#ifdef XIAOTAI_START209
    x209_wire(buf,n,result,delta);
#endif
    if(!d1_on())return;
    unsigned seq=xbb_load(dq196);
    if(session!=seq){
        session=seq;w.phase=seen=0;
    }
#ifdef XIAOTAI_PACE206
    if(result || delta!=1 || !n || n>wire206.remaining)wire206.remaining=0;
    else wire206.remaining-=n;
#endif
    xbb_word *p=tx203[3],*q=tx203[4];
    if(result || delta!=1 || !n || n>125){
        x7_inc(p+7);w.phase=0;return;
    }
    unsigned now=XBB_CLOCK(),complete=0;
    x7_inc(p);
    for(unsigned i=0;i<n;i++){
#ifdef XIAOTAI_K_PACE
        int rc=xbb_load(&ew_running)==seq ? xh_wire_byte(&w,buf[i],now) : byte203(&w,buf[i]);
#else
        int rc=byte203(&w,buf[i]);
#endif
        if(!rc)continue;
        if(rc<0){x7_inc(p+2-rc);continue;}
        ++complete;
        x7_inc(p+(rc==0xa1?1:2));
        if(rc!=0xa1)continue;
#ifdef XIAOTAI_PACE206
        unsigned hits=xbb_load(tx203[5]+7)+xbb_load(tx203[5]+6);
#endif
        complete203(w.crc,now,seen && now-last<5U);
#ifdef XIAOTAI_PACE206
        if(hits!=xbb_load(tx203[5]+7)+xbb_load(tx203[5]+6))wire206.prior=3;
        wire206.last=now;wire206.seen=1;
#endif
        if(seen){
            unsigned dt=now-last;
            x7_inc(q+(dt<5?0:dt<12?1:dt<25?2:dt<40?3:4));
            if(dt>xbb_load(q+5)){
                xbb_store(q+5,dt);xbb_store(q+6,now);
            }
        }
        last=now;seen=1;
    }
    if(complete>1)x7_inc(p+6);
    xbb_store(tx203[6]+7,w.phase);
}
int br28_format203(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=8)return 0;
    xbb_word *p=tx203[part];
    return snprintf(s,cap,"[X203T] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
