/* Single RTC writer, one audio stream. Snapshot only after owner detaches.
 * Match full frame ids. Reused slots and unseen removals are unknown. */
static xbb_word tx198[6][8] XBB_STORAGE;
typedef struct {
    unsigned id,at,state;
#ifdef XIAOTAI_WX199
    unsigned repaired;
    unsigned short seq;
    unsigned char seen,copy;
#endif
} frame198;
static frame198 track198[64];
static unsigned packet198,prior_gap198;
#ifdef XIAOTAI_WX199
#include "xiaotai_tx199.inc"
#endif
extern unsigned x196_round(void);
int br28_wx198_active(void){return x196_round()==4;}
static void reset198(void)
{
    for(unsigned i=0;i<6;i++)
        for(unsigned j=0;j<8;j++)xbb_store(&tx198[i][j],0);
    for(unsigned i=0;i<64;i++)track198[i].state=0;
    prior_gap198=0;
#ifdef XIAOTAI_WX199
    reset199();
#endif
}
void br28_select198(unsigned ms)
{
    if(owner197() && xbb_load(&x7_phase)==5 && postpoll197)
        x7_inc(tx198[0]+(!ms?0:ms<=10?1:ms==20?2:3));
}
void br28_admit198(unsigned id,unsigned at)
{
    unsigned session=xbb_load(&x4_active);
    if(session && xbb_load(dq196) && !xbb_load(&x7_owner))x7_audio(session);
    if(!owner197())return;
    frame198 *f=&track198[id&63];
    f->id=id;f->at=at;f->state=1;
#ifdef XIAOTAI_WX199
    f->seq=f->seen=f->copy=0;
    f->repaired=0;
#endif
    unsigned age=XBB_CLOCK()-at;
    xbb_word *p=tx198[0]+4;
    x7_inc(p);
    xbb_store(p+1,xbb_load(p+1)+age);
    max197(p+2,age);
    if(age>=15)x7_inc(p+3);
}
void br28_packet198(unsigned id)
{
    if(owner197())packet198=id;
}
static void udp198(unsigned now)
{
#ifdef XIAOTAI_199D1
    d1_observe(0,now);
#endif
    frame198 *f=&track198[packet198&63];
    xbb_word *p=tx198[1],*g=tx198[2];
    unsigned gap=xbb_load(tx197[T197_UDP])?now-last197[T197_UDP-1]:0;
    if(prior_gap198>=35 && gap<15)x7_inc(g);
    prior_gap198=gap;
    if(f->id!=packet198 || f->state!=1){x7_inc(g+1);return;}
    unsigned age=now-f->at;
    x7_inc(p);
    xbb_store(p+1,xbb_load(p+1)+age);
    max197(p+2,age);
    x7_inc(p+(age<5?3:age<10?4:age<20?5:age<30?6:7));
    if(gap>=35){
        x7_inc(g+(age>=15?2:3));
        max197(g+4,age);
    }
    if(age>=30 && age==xbb_load(p+2))xbb_store(g+5,now-origin197);
    if(gap && gap<15)x7_inc(g+(age>=15?6:7));
}
void br28_remove198(unsigned id,unsigned reason)
{
    if(!owner197())return;
    frame198 *f=&track198[id&63];
    x7_inc(tx198[4]+(reason<7?reason:7));
    if(f->id==id && f->state==1)f->state=2+reason;
}
void br28_request198(unsigned id,unsigned seq,unsigned found)
{
    if(!owner197())return;
    frame198 *f=&track198[id&63];
#ifdef XIAOTAI_WX199
    request199(f,id,seq);
#endif
    xbb_word *p=tx198[3];
    x7_inc(p+(seq==1?0:seq?2:4)+!found);
    if(!found)x7_inc(tx198[5]+(f->id==id && f->state>=2 && f->state<9?f->state-2:7));
    if(seq==1 && f->id==id && f->state)
        max197(p+6+!found,XBB_CLOCK()-f->at);
}
int br28_format198(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=6)return 0;
    xbb_word *p=tx198[part];
    return snprintf(s,cap,"[X198] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
