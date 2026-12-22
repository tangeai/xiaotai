/* One RTC owner for rows 0,1,2,4,5,6. Row 3 is written by Wi-Fi UART TX.
 * No payload storage. A successful netconn return is not a radio ACK. */
static xbb_word tx199[7][8] XBB_STORAGE;
static unsigned id199,attempt199,level199,copies199,size199,chunk199,chunk_at199;
#ifdef XIAOTAI_199D1
#include "xiaotai_rx199d1.inc"
#endif
#ifdef XIAOTAI_WX200
#include "xiaotai_tx200.inc"
#endif
static void reset199(void)
{
#ifdef XIAOTAI_WX200
    reset200();
#endif
#ifdef XIAOTAI_199D1
    d1_reset();
#endif
    for(unsigned i=0;i<7;i++)
        for(unsigned j=0;j<8;j++)xbb_store(&tx199[i][j],0);
    chunk199=0;
}
void br28_packet199(unsigned id,unsigned attempt,unsigned level,unsigned copies,unsigned size)
{
    if(!owner197())return;
    id199=id;attempt199=attempt;level199=level;copies199=copies;size199=size;
}
static void udp199(void)
{
    xbb_word *p=tx199[0];
    frame198 *f=&track198[id199&63];
    int match=f->state && f->id==id199;
#ifdef XIAOTAI_WX203
    if(match)send203(id199,attempt199,0);
#endif
    if(attempt199){
        x7_inc(p+5);
        if(!match){x7_inc(p+6);return;}
        f->repaired=XBB_CLOCK();
        f->seen=1;
        return;
    }
#ifdef XIAOTAI_WX200
    fresh200(id199);
#endif
    x7_inc(p+(copies199?2:level199?1:0));
    xbb_store(p+3,xbb_load(p+3)+size199);
    max197(p+4,size199);
    if(copies199){
        frame198 *prior=&track198[(id199-1U)&63];
        if(prior->state && prior->id==id199-1U)prior->copy=1;
        else x7_inc(p+7);
    }
}
static void request199(frame198 *f,unsigned id,unsigned seq)
{
#ifdef XIAOTAI_199D1
    if(seq)d1_observe(seq==1?1:2,XBB_CLOCK());
#endif
    xbb_word *p=tx199[1],*a=tx199[2],*c=tx199[4];
    if(!f->state || f->id!=id){x7_inc(a+7);return;}
#ifdef XIAOTAI_WX200
    request200(id,seq);
#ifdef XIAOTAI_WX203
    nack203_note(f,id,seq);
#endif
#endif
    unsigned now=XBB_CLOCK(),age=now-f->at;
    if(seq==1){
        x7_inc(a+(age<40?0:age<80?1:age<120?2:3));
        x7_inc(c+!!f->copy);
    }else if(seq>1){
        x7_inc(c+2+!!f->copy);
        if(seq==f->seq)x7_inc(a+4);
        if(!f->seq)x7_inc(a+5);
        if(f->seen){
            unsigned dt=now-f->repaired;
            x7_inc(p+(dt<20?0:dt<50?1:dt<80?2:dt<120?3:4));
            max197(p+5,dt);
        }else x7_inc(p+6);
        max197(p+7,seq);
        if(age>=240)x7_inc(a+6);
    }else x7_inc(c+4);
    if(seq && seq<f->seq)x7_inc(c+5);
    if(seq>f->seq)f->seq=(unsigned short)seq;
    if(f->state==1)x7_inc(c+6);
    else x7_inc(c+7);
}
/* Observe the SDK's <=125 B UART chunks. Start is immediately before
 * cbuf_read, end is after the TX-end semaphore, before any SRDY wait. */
static void wifi199(unsigned kind,unsigned n)
{
    xbb_word *p=tx199[3];
    if(kind==9){
        chunk_at199=XBB_CLOCK();
        chunk199=n;
        x7_inc(p+(n<=125?0:n<=500?1:n<=1000?2:3));
    }else if(kind==1 && chunk199){
        if(n!=(chunk199>125?125:chunk199))x7_inc(p+4);
    }else if(kind==10 && chunk199){
        unsigned dt=XBB_CLOCK()-chunk_at199;
        if(dt>=5)x7_inc(p+(dt<10?5:dt<20?6:7));
        chunk199=0;
    }
}
void br28_peer199(unsigned row,unsigned a,unsigned b,unsigned c,unsigned d)
{
    if(!owner197() || row>2)return;
    xbb_word *p=tx199[5];
    if(!row){
        x7_inc(p);
        xbb_store(p+1,a);
#ifdef XIAOTAI_WX203
        feedback203_note(a,b,c,d);
#endif
        if(b && b<=65535U){
            x7_inc(p+2);
            xbb_store(p+3,xbb_load(p+3)+b);
            max197(p+4,b);
        }
        max197(p+5,c);
        if(d)x7_inc(p+6);
        xbb_store(p+7,XBB_CLOCK()-origin197);
    }else{
        p=tx199[6]+4*(row-1);
        xbb_store(p,a);xbb_store(p+1,b);xbb_store(p+2,c);xbb_store(p+3,d);
    }
}
int br28_format199(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=7)return 0;
    xbb_word *p=tx199[part];
    return snprintf(s,cap,"[X199T] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
