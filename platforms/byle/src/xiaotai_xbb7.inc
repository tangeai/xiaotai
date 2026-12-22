/* XBB7: identify the task delivering audio independently of the other RTC
 * loops. D3 also reads the live TCB in OS_StackSwitch. No addresses are logged. */
#ifdef XBB_NATIVE
#include "byle_rtc_task.h"
#else
#define X7_RAM
#endif
/* Zeroed before the first tick, including while the audio service is down. */
static xbb_word x7_owner;
static xbb_word x7_ticks[2] XBB_STORAGE,x7_hits[2] XBB_STORAGE;
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
enum { X7_STAGES=25 };
#if (XIAOTAI_DIAG_PROFILE >= 190 && XIAOTAI_DIAG_PROFILE <= 209)
/* UART consumer and producers only. No logging, no locks or API calls here.
 * Producer totals are estimates when several senders run concurrently. */
static xbb_word x9_tot[11];
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
static xbb_word x10_nomem,x10_key[3],x10_hit[3];
static unsigned x10_base[3];
#endif
#ifdef XIAOTAI_WX197
static void wifi197(unsigned,unsigned);
#endif
__attribute__((noinline)) void xbb9_note(unsigned kind,unsigned n)
{
    if(!xbb_load(&x4_active))return;
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
#ifdef XIAOTAI_WX197
    wifi197(kind,n);
#endif
    if(kind==1)xbb_store(x10_key+2,X7_SELF());
#endif
    unsigned j,inc=1;
    switch(kind){
    case 0: j=n?1:0;break;
    case 1: xbb_store(x9_tot+2,xbb_load(x9_tot+2)+1);j=3;inc=n;break;
    case 2: if(!n)return;j=4;break;
    case 3: if(!n)return;j=5;break;
    case 4: if(!n)return;j=6;break;
    case 5: j=n?7:8;break;
    case 6: j=9;break;
    case 8: if(!n)return;j=10;break;
    default:return;
    }
    xbb_store(x9_tot+j,xbb_load(x9_tot+j)+inc);
}
#endif
static unsigned x8_rx;
static xbb_word x8_arm,x8_skip,x8_first,x8_resume;
static xbb_word x8_stat[10][3],x8_push[3];
int xbb8_pause(unsigned now)
{
    unsigned at=xbb_load(&x8_arm);
    if(!at || !xbb_load(&x4_active) || xbb_load(&x8_resume))return 0;
    unsigned elapsed=now-at;
    if(elapsed>=0x80000000U)return 0;
    if(elapsed>=4000U){xbb_store(&x8_resume,now);return 0;}
    if(!xbb_load(&x8_skip))xbb_store(&x8_first,now);
    xbb_store(&x8_skip,xbb_load(&x8_skip)+1);
    return 1;
}
/* All TGTRP producers, approximate if concurrent. */
__attribute__((noinline)) void xbb8_result(int rc)
{
#ifdef XIAOTAI_DIAG193
    d193_result(rc);
#endif
    if(!xbb_load(&x4_active))return;
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
    if(rc==-2)xbb_store(&x10_nomem,xbb_load(&x10_nomem)+1);
#endif
    xbb_word *p=x8_push+(rc==0?0:rc==-3?1:2);
    xbb_store(p,xbb_load(p)+1);
}
#else
enum { X7_STAGES=13 };
#endif
static xbb_word x7_phase XBB_STORAGE,x7_wall[X7_STAGES] XBB_STORAGE;
static xbb_word x7_run[2][X7_STAGES] XBB_STORAGE,x7_time[8] XBB_STORAGE;
static unsigned x7_wbase[X7_STAGES],x7_rbase[2][X7_STAGES],x7_tbase[8];
static __attribute__((always_inline)) inline void x7_inc(xbb_word *p)
{xbb_store(p,xbb_load(p)+1U);}
#if defined(XIAOTAI_DIAG191) || defined(XIAOTAI_LEAN205)
#include "xiaotai_diag191.inc"
#endif
#ifdef XIAOTAI_WX197
#include "xiaotai_tx197.inc"
#endif
/* One audio-owner task. No clock service or task name lookup in these hooks.
 * Each token carries previous phase and start tick, so nested sends restore
 * the enclosing poll. Stage 14 denotes the alternate timer dispatch. */
__attribute__((noinline)) unsigned xbb7_stage(unsigned k)
{
    unsigned owner=xbb_load(&x7_owner);
    if(!owner || X7_SELF()!=owner)return 0;
#ifdef XIAOTAI_WX196
#ifdef XIAOTAI_WX197
    if(k==7)seen197=xbb_load(&posted197);
    if(k==5)postpoll197=1;
    time197(k,1);
#endif
    if(k==19 && xbb_load(dq196)){
        unsigned now=X7_NOW();
        if(xbb_load(dq196+1)){
            unsigned ms=(now-xbb_load(dq196+2))*10U;
            if(ms>xbb_load(dq196+3))xbb_store(dq196+3,ms);
            x7_inc(dq196+4+(ms<15?0:ms<=25?1:ms<35?2:ms<60?3:4));
        }
        xbb_store(dq196+2,now);
        x7_inc(dq196+1);
    }
#endif
    if(k==14)k=4;
    unsigned prev=k==1?0:xbb_load(&x7_phase);
    unsigned token=(k<<8)|prev;
    if(k==8 || k==9){
        token|=X7_NOW()<<16;
        x7_inc(&x7_time[k==8?0:4]);
    }
    if(k>=15)token|=X7_NOW()<<16;
#ifdef XIAOTAI_DIAG191
    d3_phase(k,1);
#endif
    xbb_store(&x7_phase,k);
    return token;
}
__attribute__((noinline)) void xbb7_restore(unsigned token)
{
    if(!token || X7_SELF()!=xbb_load(&x7_owner))return;
    unsigned k=(token>>8)&255U;
#ifdef XIAOTAI_WX197
    if(k==5)postpoll197=0;
    time197(k,0);
#endif
    if(k==8 || k==9){
        unsigned dt=(X7_NOW()-(token>>16))&65535U;
        xbb_word *a=&x7_time[k==8?0:4];
        x7_inc(a+1);xbb_store(a+2,xbb_load(a+2)+dt);
        if(dt>xbb_load(a+3))xbb_store(a+3,dt);
    }
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
    if(k>=15 && k<25){
        unsigned dt=(X7_NOW()-(token>>16))&65535U;
        xbb_word *a=x8_stat[k-15];
        x7_inc(a);xbb_store(a+1,xbb_load(a+1)+dt);
        if(dt>xbb_load(a+2))xbb_store(a+2,dt);
    }
#endif
#ifdef XIAOTAI_DIAG191
    d3_phase(token&255U,0);
#endif
    xbb_store(&x7_phase,token&255U);
}
/* One writer per core. No RTOS calls, storage allocation or lock in the ISR. */
X7_RAM void xbb7_tick(unsigned core,unsigned current)
{
    unsigned owner=xbb_load(&x7_owner);
    if(!owner || core>1)return;
    xbb_store(&x7_ticks[core],xbb_load(&x7_ticks[core])+1);
    unsigned k=xbb_load(&x7_phase);
    if(k>=X7_STAGES)return;
    if(!core)x7_inc(&x7_wall[k]);
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
    if(!core && current)
        for(unsigned i=0;i<3;i++)if(current==xbb_load(x10_key+i))x7_inc(x10_hit+i);
#endif
    if(current==owner){x7_inc(&x7_hits[core]);x7_inc(&x7_run[core][k]);}
}
typedef struct {
    uint16_t loops[4],age,gap,hit[2],ticks[2],miss;
    uint8_t owner,flags;
    uint16_t gen,tx[15];
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
    uint16_t push[3],mem[4];
#if (XIAOTAI_DIAG_PROFILE >= 190 && XIAOTAI_DIAG_PROFILE <= 209)
    uint16_t wifi[11];
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
    uint32_t wire;
    uint16_t level,history,nomem,cpu[3];
#endif
#endif
#endif
    uint16_t wall[X7_STAGES],time[8],phase;
} x7_row;
static x7_row x7_rows[X6_CAP] XBB_STORAGE;
static struct {
    unsigned id,key[4],count[4],last[4],gap[4],owner,flags;
} x7;
static unsigned x7_base[4];
static atomic_uint x7_busy,x7_miss;
static void x7_begin(void)
{
    xbb_store(&x7_owner,0);
#ifdef XIAOTAI_WX196
    extern unsigned x195_seq(void);
    for(unsigned j=1;j<9;j++)xbb_store(dq196+j,0);
#ifdef XIAOTAI_PACE206
    extern unsigned x196_paced(void);
    xbb_store(dq196,x196_paced()?x195_seq():0);
#else
    xbb_store(dq196,x196_round()?x195_seq():0);
#endif
#ifdef XIAOTAI_WX197
    reset197();
#endif
#endif
#ifdef XIAOTAI_DIAG191
    d191_begin();
#endif
    xbb_store(&x7_phase,0);
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
#if (XIAOTAI_DIAG_PROFILE >= 190 && XIAOTAI_DIAG_PROFILE <= 209)
    for(unsigned j=0;j<11;j++)xbb_store(x9_tot+j,0);
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
    xbb_store(&x10_nomem,0);
    for(unsigned j=0;j<3;j++){xbb_store(x10_key+j,0);x10_base[j]=xbb_load(x10_hit+j);}
#endif
#endif
    x8_rx=0;xbb_store(&x8_arm,0);xbb_store(&x8_first,0);
    xbb_store(&x8_resume,0);xbb_store(&x8_skip,0);
    for(unsigned j=0;j<3;j++){
        xbb_store(x8_push+j,0);
        for(unsigned i=0;i<10;i++)xbb_store(&x8_stat[i][j],0);
    }
#endif
    for(unsigned j=0;j<8;++j){
        if(j%4==3)xbb_store(&x7_time[j],0);
        x7_tbase[j]=xbb_load(&x7_time[j]);
    }
    for(unsigned j=0;j<X7_STAGES;++j){
        x7_wbase[j]=xbb_load(&x7_wall[j]);
        for(unsigned c=0;c<2;++c)x7_rbase[c][j]=xbb_load(&x7_run[c][j]);
    }
    for(unsigned c=0;c<2;++c){
        x7_base[c]=xbb_load(&x7_hits[c]);
        x7_base[c+2]=xbb_load(&x7_ticks[c]);
    }
    atomic_store_explicit(&x7_miss,0,memory_order_relaxed);
}
/* Never wait for another core. Lazily change epoch under the writer gate. */
static int x7_enter(unsigned id)
{
    if(atomic_exchange_explicit(&x7_busy,1,memory_order_acquire)){
        atomic_fetch_add_explicit(&x7_miss,1,memory_order_relaxed);return 0;
    }
    if(id!=xbb_load(&x4_active)){
        atomic_store_explicit(&x7_busy,0,memory_order_release);return 0;
    }
    if(id!=x7.id){memset(&x7,0,sizeof(x7));x7.id=id;}
    return 1;
}
static void x7_leave(void){atomic_store_explicit(&x7_busy,0,memory_order_release);}
static unsigned x7_slot(unsigned key)
{
    if(key)for(unsigned i=0;i<4;++i){
        if(!x7.key[i])x7.key[i]=key;
        if(x7.key[i]==key)return i;
    }
    x7.flags|=2;return 4;
}
static void x7_loop(unsigned now)
{
    unsigned id=xbb_load(&x4_active);
    if(!id || !x7_enter(id))return;
    unsigned i=x7_slot(X7_SELF());
    if(i<4){
        unsigned delta=now-x7.last[i];
        if(x7.count[i] && delta>x7.gap[i])x7.gap[i]=delta;
        x7.last[i]=now;++x7.count[i];
    }
    x7_leave();
}
static void x7_audio(unsigned id)
{
    unsigned key=X7_SELF();
    if((key && key==xbb_load(&x7_owner)) || !x7_enter(id))return;
    unsigned i=x7_slot(key);
    if(i<4){
        if(x7.owner && x7.owner!=i+1)x7.flags|=4;
        x7.owner=i+1;xbb_store(&x7_owner,key);
    }
    x7_leave();
}
static void x7_sample(unsigned id,unsigned pos,unsigned generation,const unsigned *tx)
{
    x7_row *p=&x7_rows[pos];
    memset(p,0,sizeof(*p));
    p->phase=xbb_load(&x7_phase);
#if (XIAOTAI_DIAG_PROFILE >= 190 && XIAOTAI_DIAG_PROFILE <= 209)
    for(unsigned j=0;j<11;j++)p->wifi[j]=xbb_load(x9_tot+j);
#endif
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
    for(unsigned j=0;j<3;j++)p->push[j]=xbb_load(x8_push+j);
    for(unsigned j=0;j<4;j++)p->mem[j]=xbb_load(&x8_stat[j/2][j%2]);
#endif
    for(unsigned j=0;j<X7_STAGES;++j)p->wall[j]=(uint16_t)(xbb_load(&x7_wall[j])-x7_wbase[j]);
    for(unsigned j=0;j<8;++j)p->time[j]=(uint16_t)(xbb_load(&x7_time[j])-x7_tbase[j]);
    p->gen=(uint16_t)generation;
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
    p->nomem=xbb_load(&x10_nomem);
    if(tx){p->wire=tx[15];p->level=tx[16];p->history=tx[17];}
    for(unsigned j=0;j<3;j++)p->cpu[j]=xbb_load(x10_hit+j)-x10_base[j];
#endif
    if(tx){
        for(unsigned i=0;i<14;i++)p->tx[i]=(uint16_t)tx[i];
        p->tx[12]=x6_time(tx[12]);
        p->tx[14]=x6_time(tx[14]/128U);
    }else p->flags=8;
    p->age=65535;
    if(!x7_enter(id)){p->flags|=1;return;}
    p->owner=x7.owner;p->flags|=x7.flags;
    for(unsigned i=0;i<4;++i){
        p->loops[i]=(uint16_t)x7.count[i];
        if(x7.owner==i+1 && x7.count[i]){
            p->age=x6_time(jiffies_msec()-x7.last[i]);p->gap=x6_time(x7.gap[i]);
        }
        x7.gap[i]=0;
    }
    for(unsigned c=0;c<2;++c){
        p->hit[c]=(uint16_t)(xbb_load(&x7_hits[c])-x7_base[c]);
        p->ticks[c]=(uint16_t)(xbb_load(&x7_ticks[c])-x7_base[c+2]);
    }
    p->miss=(uint16_t)atomic_load_explicit(&x7_miss,memory_order_relaxed);
    x7_leave();
}
static __attribute__((noinline)) void x7_print(unsigned id,unsigned first,unsigned end)
{
    char line[150];
#if !defined(XIAOTAI_REC205) && !defined(XIAOTAI_LEAN205)
#ifdef XIAOTAI_DIAG191
    d191_print(id);
#endif
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
    snprintf(line,sizeof(line),"[XBB8] id=%u start=%u arm=%u first=%u resume=%u skipped=%u\n",
        id,x4.start,xbb_load(&x8_arm),xbb_load(&x8_first),xbb_load(&x8_resume),xbb_load(&x8_skip));
    XBB_OUTPUT(line);
    for(unsigned j=0;j<10;j++){
        snprintf(line,sizeof(line),"[XBB8D] id=%u stage=%u count=%u ticks=%u max=%u\n",
            id,j+15,xbb_load(x8_stat[j]),xbb_load(x8_stat[j]+1),xbb_load(x8_stat[j]+2));
        XBB_OUTPUT(line);
    }
#endif
    for(unsigned c=0;c<2;++c){
        snprintf(line,sizeof(line),"[XBB7C] id=%u core=%u hit=",id,c);XBB_OUTPUT(line);
        for(unsigned j=0;j<X7_STAGES;++j){
            snprintf(line,sizeof(line),"%s%u",j?":":"",xbb_load(&x7_run[c][j])-x7_rbase[c][j]);
            XBB_OUTPUT(line);
        }
        XBB_OUTPUT("\n");
    }
#endif
    for(unsigned k=first;k<end;++k){
        unsigned i=k%X6_CAP;
        const x7_row *p=&x7_rows[i];
#if (XIAOTAI_DIAG_PROFILE >= 190 && XIAOTAI_DIAG_PROFILE <= 209)
#if ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
        snprintf(line,sizeof(line),"[XBB10] id=%u ms=%u trp=",id,x4.net[i].ms);XBB_OUTPUT(line);
        if(p->flags&8)XBB_OUTPUT("NA");
        else {snprintf(line,sizeof(line),"%u:%u:%u",p->wire,p->level,p->history);XBB_OUTPUT(line);}
        snprintf(line,sizeof(line)," nomem=%u cpu=%u:%u:%u\n",p->nomem,p->cpu[0],p->cpu[1],p->cpu[2]);XBB_OUTPUT(line);
#endif
        const uint16_t *w=p->wifi;
        snprintf(line,sizeof(line),"[XBB9] id=%u ms=%u lead=%u:%u chunks=%u bytes=%u txerr=%u early=%u late=%u buf=%u:%u:%u reseterr=%u\n",
            id,x4.net[i].ms,w[0],w[1],w[2],w[3],w[4],w[5],w[6],w[7],w[8],w[9],w[10]);
        XBB_OUTPUT(line);
#endif
#if (XIAOTAI_DIAG_PROFILE >= 189 && XIAOTAI_DIAG_PROFILE <= 209)
        snprintf(line,sizeof(line),"[XBB8S] id=%u ms=%u push=%u:%u:%u mem=%u:%u:%u:%u\n",
            id,x4.net[i].ms,p->push[0],p->push[1],p->push[2],p->mem[0],p->mem[1],p->mem[2],p->mem[3]);
        XBB_OUTPUT(line);
#endif
#if !defined(XIAOTAI_REC205) && !defined(XIAOTAI_LEAN205)
        snprintf(line,sizeof(line),"[XBB7P] id=%u ms=%u stage=%u tx=%u:%u:%u:%u lock=%u:%u:%u:%u wall=",
            id,x4.net[i].ms,p->phase,p->time[0],p->time[1],p->time[2],p->time[3],
            p->time[4],p->time[5],p->time[6],p->time[7]);XBB_OUTPUT(line);
        for(unsigned j=0;j<X7_STAGES;++j){
            snprintf(line,sizeof(line),"%s%u",j?":":"",(unsigned)p->wall[j]);XBB_OUTPUT(line);
        }
        XBB_OUTPUT("\n");
        snprintf(line,sizeof(line),"[XBB7] id=%u ms=%u owner=%u loops=%u:%u:%u:%u age=",
            id,x4.net[i].ms,p->owner,p->loops[0],p->loops[1],p->loops[2],p->loops[3]);
        XBB_OUTPUT(line);
        if(p->age==65535)XBB_OUTPUT("NA");
        else{snprintf(line,sizeof(line),"%u",p->age);XBB_OUTPUT(line);}
        snprintf(line,sizeof(line)," gap=%u hit=%u:%u ticks=%u:%u miss=%u flags=%u\n",
            p->gap,p->hit[0],p->hit[1],p->ticks[0],p->ticks[1],p->miss,p->flags);
        XBB_OUTPUT(line);
#endif
        snprintf(line,sizeof(line),"[XBB7T] id=%u ms=%u gen=%u v=",id,x4.net[i].ms,p->gen);
        XBB_OUTPUT(line);
        if(p->flags&8)XBB_OUTPUT("NA");
        else for(unsigned n=0;n<15;++n){
            snprintf(line,sizeof(line),"%s%u",n?":":"",(unsigned)p->tx[n]);XBB_OUTPUT(line);
        }
        XBB_OUTPUT("\n");
        if((k&1U)==1U)XBB_PAUSE_OUTPUT();
    }
}
