/* RTC owns rows 0/1. UART consumer owns row 2. Power commands are
 * cumulative from boot, and do not assert that the module changed state. */
extern int phone201_active(unsigned);
static xbb_word tx201[3][8] XBB_STORAGE;
static xbb_word power201[8];
static unsigned char mid201[64];
static unsigned repeat201,last_mid201,have_mid201,path201,dma_at201,dma_valid201;
#ifdef XIAOTAI_WX202
#include "xiaotai_tx202.inc"
#endif
#ifdef XIAOTAI_WX203
#include "xiaotai_tx203.inc"
#endif
static void reset201(void)
{
#ifdef XIAOTAI_WX203
    reset203();
#endif
#ifdef XIAOTAI_WX202
    reset202();
#endif
    for(unsigned i=0;i<3;i++)for(unsigned j=0;j<8;j++)xbb_store(tx201[i]+j,0);
    for(unsigned i=0;i<64;i++)mid201[i]=0;
    repeat201=have_mid201=path201=dma_valid201=0;
}
static int allow201(unsigned id,unsigned idle)
{
    if(!owner197())return 0;
    xbb_word *p=tx200[0];
    unsigned slot=id&63,now=XBB_CLOCK();
#ifdef XIAOTAI_WX203
    /* Never double-submit in a fresh turn. The idle opportunity is best
     * effort, not a timer and never a reason to hold a new voice frame. */
    if(!idle)return 0;
    int recent=now-feedback203<2000U;
    if(recent && xbb_load(tx199[5]) && !healthy203)return 0;
    int boost=recent && loss203 && repeat201 && now-(repeat201-1)<1200;
    unsigned spacing=boost?140:400;
#else
    unsigned spacing=400;
#endif
    frame198 *f=track198+slot;
    if(f->state!=1 || f->id!=id || f->seq || f->seen || f->copy ||
       protection200[slot]==2 || mid201[slot]>=2)return 0;
    x7_inc(p);
    unsigned age=now-f->at;
#ifdef XIAOTAI_WX202
    if(pre202[slot]){
        if(age<12U || age>56U){x7_inc(extra202+7);x7_inc(p+1);return 0;}
    }else
#endif
    if(age<(idle?5U:12U) || age>(idle?27U:36U)){x7_inc(p+1);return 0;}
    int mid=!protection200[slot];
    /* Protect ongoing near speech only on a recent repeated request.
     * Reserve at least three copy credits for a new onset. */
    if(mid && (!idle || !mid201[slot] || !repeat201 ||
               now-(repeat201-1)>1200 || (have_mid201 && now-last_mid201<spacing))){
        x7_inc(p+2);return 0;
    }
    if(mid)x7_inc(tx201[1]+7);
#ifdef XIAOTAI_WX202
    /* Six credits maximum. Save at least one for current voice and
     * prefer the nearer predecessor when we cannot cover both. */
    unsigned cost=mid?48U:pre202[slot]==2?36U:pre202[slot]?24U:12U;
    if(credit200<cost){
        if(pre202[slot])x7_inc(extra202+6);
        x7_inc(p+3);return 0;
    }
#ifdef XIAOTAI_WX203
    if(boost){credit200-=8;x7_inc(tx203[2]+5);}
    else credit200-=12;
#else
    credit200-=12;
#endif
#else
    if(credit200<(mid?40U:10U)){x7_inc(p+3);return 0;}
    credit200-=10;
#endif
    if(mid){last_mid201=now;have_mid201=1;}
#ifdef XIAOTAI_WX203
    copy_id203=id;
#endif
    start200=now;
    path201=mid?3:idle?1:2;
    mid201[slot]=4; /* attempted, including a failed send. No retry debt. */
    x7_inc(tx201[0]+path201-1);
    return 1;
}
int br28_idle201_allow(unsigned id){return allow201(id,1);}
static void copy201_done(unsigned id,int rc)
{
    if(!path201)return;
    if(!rc){
#ifdef XIAOTAI_WX203
        send203(id,0,1);
#endif
#ifdef XIAOTAI_WX202
        if(pre202[id&63])x7_inc(extra202+1+pre202[id&63]);
#endif
        x7_inc(tx201[0]+path201+2);
        if(path201!=3)protection200[id&63]=2;
        mid201[id&63]=(unsigned char)(path201==3?3:path201==1?2:5);
    }
    path201=0;
}
static void request201(unsigned slot,unsigned seq)
{
#ifdef XIAOTAI_WX202
    if(seq && pre202[slot] && protection200[slot]==2)x7_inc(extra202+4+(seq>1));
#endif
    if(seq>1)repeat201=XBB_CLOCK()+1;
    if(seq && (mid201[slot]==2 || mid201[slot]==5))
        x7_inc(tx201[1]+(mid201[slot]==2?0:2)+(seq>1));
    if(seq && mid201[slot]==3)x7_inc(tx201[0]+(seq>1?7:6));
}
/* Command opcodes checked in the pinned lnwifi archive. Observe only. */
void br28_power201(unsigned rx,unsigned cmd)
{
    if(rx){
        if(cmd==0x22)x7_inc(power201+3);
        if(cmd==0x54 || cmd==0xa6)x7_inc(power201+4);
        if(cmd==0xa1)x7_inc(power201+5);
    }else{
        if(cmd==0x21)x7_inc(power201);
        if(cmd==0x28)x7_inc(power201+1);
        if(cmd==0x29)x7_inc(power201+2);
        if(cmd==0xa1)x7_inc(power201+6);
        if(cmd==0xa6)x7_inc(power201+7);
    }
}
static void ready201(int result)
{
    if(!dma_valid201 || !d1_on())return;
    dma_valid201=0;
    unsigned elapsed=XBB_CLOCK()-dma_at201;
    xbb_word *p=tx201[2];
    x7_inc(p);xbb_store(p+1,xbb_load(p+1)+elapsed);max197(p+2,elapsed);
    x7_inc(p+(elapsed==0?3:elapsed<5?4:elapsed<10?5:6));
    if(result)x7_inc(p+7);
}
int br28_format201(char *s,unsigned cap,unsigned now,unsigned seq,unsigned part)
{
    if(seq!=xbb_load(dq196) || part>=4)return 0;
    xbb_word *p=part==3?power201:tx201[part];
    return snprintf(s,cap,"[X201T] %u %u %u %u:%u:%u:%u:%u:%u:%u:%u\n",
        now,seq,part,xbb_load(p),xbb_load(p+1),xbb_load(p+2),xbb_load(p+3),
        xbb_load(p+4),xbb_load(p+5),xbb_load(p+6),xbb_load(p+7));
}
