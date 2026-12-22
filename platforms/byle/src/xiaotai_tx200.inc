#include "../runtime/include/xiaotai_start209.h"
/* Counters 0 and 1 are owned by RTC, 2 by the UART consumer.
 * Onset is published by the SSP worker. No microphone samples cross tasks. */
extern int phone200_recent(unsigned now);
static xbb_word tx200[3][8] XBB_STORAGE;
static unsigned credit200,start200;
static unsigned char protection200[64];
#ifdef XIAOTAI_WX201
#include "xiaotai_tx201.inc"
#endif
static void reset200(void)
{
#ifdef XIAOTAI_WX201
    reset201();
#endif
    for(unsigned i=0;i<3;i++)for(unsigned j=0;j<8;j++)xbb_store(tx200[i]+j,0);
    for(unsigned i=0;i<64;i++)protection200[i]=0;
    credit200=0;start200=0;
}
static void fresh200(unsigned id)
{
    unsigned slot=id&63;
    protection200[slot]=phone200_recent(XBB_CLOCK())?1:0;
    x7_inc(tx200[1]+protection200[slot]);
#ifdef XIAOTAI_WX201
    mid201[slot]=(unsigned char)(!protection200[slot] && phone201_active(XBB_CLOCK()));
    if(mid201[slot])x7_inc(tx201[1]+6);
#endif
#ifdef XIAOTAI_WX202
    mark202(id);
    if(credit200<72)credit200++;
#else
    if(credit200<60)credit200++;
#endif
}
int br28_copy200_allow(unsigned id)
{
#ifdef XIAOTAI_WX201
    return allow201(id,0);
#else
    if(!owner197())return 0;
    xbb_word *p=tx200[0];
    x7_inc(p);
    frame198 *f=track198+(id&63);
    if(f->state!=1 || f->id!=id || f->seq || f->seen || f->copy)return 0;
    unsigned now=XBB_CLOCK(),age=now-f->at;
    if(age<12 || age>45){x7_inc(p+1);return 0;}
    if(protection200[id&63]!=1){x7_inc(p+2);return 0;}
    if(credit200<10){x7_inc(p+3);return 0;}
    credit200-=10;
    start200=now;
    return 1;
#endif
}
void br28_copy200_done(unsigned id,int rc)
{
    xbb_word *p=tx200[0];
    x7_inc(p+(rc==0?4:rc==-4096?5:6));
    max197(p+7,XBB_CLOCK()-start200);
#ifdef XIAOTAI_WX201
    copy201_done(id,rc);
#else
    if(!rc)protection200[id&63]=2;
#endif
}
static void request200(unsigned id,unsigned seq)
{
    if(!seq)return;
#ifdef XIAOTAI_WX201
    request201(id&63,seq);
#endif
    x7_inc(tx200[1]+(seq==1?2:5)+protection200[id&63]);
}
/* DMA-complete IRQ only increments a volatile sequence in the staged
 * driver. The task observes its delta and semaphore result. No RF ACK. */
void br28_dma200(unsigned delta,int result,unsigned ready,unsigned bytes)
{
    x209_uart(X9_TX,1);
    if(result)x209_uart(X9_TXERR,1);
    if(ready)x209_uart(X9_READY,1);
    if(!d1_on())return;
#ifdef XIAOTAI_WX201
    dma_at201=XBB_CLOCK();dma_valid201=1;
#endif
    xbb_word *p=tx200[2];
    x7_inc(p);
    xbb_store(p+1,xbb_load(p+1)+bytes);
    x7_inc(p+(delta==1?2:delta?4:3));
    if(result)x7_inc(p+5);
    if(ready)x7_inc(p+6);
}
void br28_ready200(int result)
{
    if(result)x209_uart(X9_WAIT,1);
#ifdef XIAOTAI_WX201
    ready201(result);
#endif
    if(result && d1_on())x7_inc(tx200[2]+7);
}
int br28_format200(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=3)return 0;
    xbb_word *p=tx200[part];
    return snprintf(s,cap,"[X200T] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
