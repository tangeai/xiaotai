/* Observation only: each live task owns exactly one bank. No hot-path atomics.
 * Volatile, aligned diagnostic copies are deliberately approximate, not C11
 * inter-thread synchronization. The control task alone aggregates/correlates.
 * No sampled field controls product admission, scheduling or object lifetime. */
#include <stdint.h>
#include <stdatomic.h>
#include <string.h>
#define U143_IMPLEMENTATION 1
#include "uplink143.h"
#ifdef U143_HOST
#define RAM
extern unsigned test_now;
extern const char *test_task;
static unsigned clock143(void){return test_now;}
static uintptr_t task143(void){return (uintptr_t)test_task;}
static const char *name143(void){return test_task;}
static int in_task143(void){return 1;}
#else
#define RAM __attribute__((section(".os_ram_code"),noinline))
extern unsigned jiffies_msec(void);
extern const char *os_current_task(void);
static unsigned clock143(void){return jiffies_msec();}
static uintptr_t task143(void){return (uintptr_t)os_current_task();}
static const char *name143(void){return os_current_task();}
static RAM int in_task143(void){int flags;__asm__ volatile("%0 = icfg":"=r"(flags));return !(flags&0xff);}
#endif
extern int xiaotai_log_try_write(int,const char*,const char*,...);
extern unsigned xiaotai_log_dropped(void);
extern unsigned byle_get_free_physical_bytes(void);
enum {NO=3,NC=32,NH=8,NB=11,NQ=8,NS=8,NR=2};
typedef struct {unsigned bin[NB],max;} hist143;
typedef struct {unsigned seq,ms,kind;uintptr_t q,node;} event143;
typedef struct {uintptr_t key;unsigned ms;} stamp143;
typedef struct {unsigned t,reason,q,f,b,rf,rb,ret,pn,pb,age,budget,window;} reject143;
typedef struct {
 uintptr_t owner;unsigned epoch,c[NC];hist143 h[NH];unsigned start[4],valid;
 stamp143 pop[2],seg[NS];uintptr_t pacer,queue;unsigned pop_ms,active,p_ms,pn,pb,budget,window;
 event143 events[NQ];unsigned seq;reject143 reject[NR];unsigned rejects;
 unsigned init_lost;
} bank143;
/* Claims protect registration/release ONLY, not measurement data. They never
 * appear in an observer's call tree. A stopped routine releases before sleep.
 * Failed registration observes nothing; it never waits or changes the task. */
static atomic_uint u143_claim[NO];
static atomic_uint u143_reg_failed;
static volatile bank143 u143_banks[NO] __attribute__((section(".sram_spinlock_section")));
static unsigned u143_reg_calls[NO]; /* written only by current claimed owner */
static RAM int prefix143(const char *a,const char *b){while(*b){if(*a++!=*b++)return 0;}return 1;}
static RAM int same143(const char *a,const char *b){while(*a&&*a==*b){a++;b++;}return *a==*b;}
static RAM int index143(void){
 if(!in_task143())return -1;
 uintptr_t me=task143();
 /* Keys are published by the claimed owner itself, cleared by that same task.
  * Other tasks only compare keys; they never update another owner's counters.
  * A missed/stale read skips observation. This is NOT a shared lock flag. */
 for(unsigned i=0;i<NO;i++)if(u143_banks[i].owner==me && me)return (int)i;
 return -1;
}
void u143_owner_start(void){
 if(!in_task143())return;
 const char *name=name143();unsigned first,last;
 if(same143(name,"xiaotai_mic")){first=0;last=1;}
 else if(prefix143(name,"rtc_thread_")){first=1;last=NO;}
 else return;
 for(unsigned i=first;i<last;i++){
  unsigned z=0;
  if(!atomic_compare_exchange_strong(&u143_claim[i],&z,1))continue;
  volatile bank143 *b=&u143_banks[i];
  /* Cumulative counters/histograms survive generations. Clear correlations
   * only, before publishing the new owner. Old task has already released. */
  b->valid=0;b->active=0;b->pacer=0;b->queue=0;
  for(unsigned j=0;j<NS;j++)b->seg[j].key=0;
  for(unsigned j=0;j<2;j++)b->pop[j].key=0;
  b->epoch++;u143_reg_calls[i]++;b->owner=task143();return;
 }
 /* Unsupported/concurrent owner is deliberately unobserved. No multiwriter
  * fallback counter is hidden here; coverage is explicitly "unknown". */
 atomic_fetch_add(&u143_reg_failed,1); /* non-hot: once per failed bootstrap */
}
void u143_owner_stop(void){int i=index143();if(i<0)return;
 u143_banks[i].owner=0;atomic_store(&u143_claim[i],0);
}
static RAM void hist143_add(volatile hist143 *h,unsigned dt){
 if(dt>=0x80000000u)return;
 unsigned b=dt<=1?0:dt<=5?1:dt<=10?2:dt<=20?3:dt<=40?4:dt<=80?5:dt<=120?6:dt<=200?7:dt<=500?8:dt<=1000?9:10;
 h->bin[b]++;if(dt>h->max)h->max=dt;
}
RAM void u143_audio_enter(void){int i=index143();if(i>=0)u143_banks[i].valid|=16u;}
RAM void u143_count(unsigned k,int rc){int i=index143();if(i<0)return;volatile bank143 *b=&u143_banks[i];
 if(k==0){b->c[0]++;b->c[rc==0?1:rc==-3?2:3]++;b->valid&=~16u;}
 else if(k==4){if((b->valid&16u)&&rc==-3)b->c[4]++;}
 else if(k==5||k==6){if(rc==-3)b->c[k]++;else if(rc)b->c[29]++;}
 else if(k<NC)b->c[k]+=(unsigned)rc;
}
RAM void u143_queue(unsigned kind,uintptr_t q,uintptr_t node,uintptr_t segments,
 unsigned frames,unsigned bytes,unsigned rf,unsigned rb,unsigned ret,unsigned reason){
 int i=index143();if(i<0)return;volatile bank143 *b=&u143_banks[i];unsigned n=clock143();
 if(kind==1){
  if(reason<NC)b->c[reason]++;
  unsigned r=b->rejects++%NR;if(b->rejects>NR)b->c[23]++;
  b->reject[r]=(reject143){n,reason,(unsigned)q,frames,bytes,rf,rb,ret,0,0,0xffffffffu,0,0};
 }else if(kind==2||kind==3||kind==4){
  if(kind!=4)b->c[kind==2?12:13]++;
  unsigned seq=b->seq+1;
  b->events[(seq-1)%NQ]=(event143){seq,n,kind,q,node};b->seq=seq;
  if(kind==3){unsigned j;for(j=0;j<2;j++)if(!b->pop[j].key)break;
   if(j==2)b->c[21]++;else b->pop[j]=(stamp143){segments,n};}
 }
}
RAM void u143_bind(uintptr_t key,uintptr_t q,uintptr_t seg,unsigned active){
 int i=index143();if(i<0)return;volatile bank143*b=&u143_banks[i];
 b->pacer=key;b->queue=q;b->active=0;
 if(active)for(unsigned j=0;j<2;j++)if(seg&&b->pop[j].key==seg){b->pop_ms=b->pop[j].ms;b->active=1;b->pop[j].key=0;break;}
}
RAM void u143_pacer(uintptr_t key,unsigned pn,unsigned pb,unsigned budget,unsigned window){
 int i=index143();if(i<0)return;volatile bank143*b=&u143_banks[i];
 b->pacer=key;b->pn=pn;b->pb=pb;b->budget=budget;b->window=window;b->p_ms=clock143();
}
RAM void u143_segment(unsigned kind,uintptr_t key,uintptr_t seg){
 (void)key;int i=index143();if(i<0)return;volatile bank143*b=&u143_banks[i];unsigned n=clock143(),j;
 for(j=0;j<NS;j++)if(seg&&b->seg[j].key==seg)break;
 if(kind==1){b->c[14]++;if(j==NS)for(j=0;j<NS;j++)if(!b->seg[j].key)break;
  if(j==NS)b->c[21]++;else b->seg[j]=(stamp143){seg,n};
  if(b->active)hist143_add(&b->h[1],n-b->pop_ms);
 }else if(kind==2||kind==3){b->c[kind==2?15:16]++;
  if(j==NS)b->c[22]++;else {if(kind==2)hist143_add(&b->h[2],n-b->seg[j].ms);b->seg[j].key=0;}
 }else if(kind==4){for(j=0;j<NS;j++)b->seg[j].key=0;b->pacer=0;}
}
RAM unsigned u143_begin(unsigned k){int i=index143();if(i<0||k>=4)return 0;volatile bank143*b=&u143_banks[i];
 if((k==1&&!(b->valid&1u))||(k>=2&&!(b->valid&2u)))return 0;
 if(b->valid&(1u<<k)){b->c[26]++;return 0;}b->start[k]=clock143();b->valid|=1u<<k;return 1u+(unsigned)i*4+k;
}
RAM void u143_end(unsigned token){if(!token)return;int i=index143();unsigned k=(token-1)%4;
 if(i<0||(token-1)/4!=(unsigned)i)return;volatile bank143*b=&u143_banks[i];
 if(!(b->valid&(1u<<k))){b->c[27]++;return;}hist143_add(&b->h[3+k],clock143()-b->start[k]);b->valid&=~(1u<<k);
}
RAM unsigned u143_now(void){return clock143();}
RAM void u143_loop(unsigned dt){int i=index143();if(i>=0)hist143_add(&u143_banks[i].h[7],dt);}
RAM void u143_retire(uintptr_t seg){int i=index143();if(i>=0)for(unsigned j=0;j<2;j++)if(u143_banks[i].pop[j].key==seg)u143_banks[i].pop[j].key=0;}

/* Everything below is control-task-only aggregation. Neither a sequence check
 * nor volatile creates an atomic snapshot. Tearing/reordering can be missed. */
typedef struct {unsigned t,lost,logdrop,c[NC];hist143 h[NH];reject143 reject[8];} view143;
typedef struct {uintptr_t q,node;unsigned ms;} correlate143;
static view143 u143_view;
static correlate143 u143_corr[8];static hist143 u143_residence;
static unsigned u143_read[NO],u143_epoch[NO],u143_over,u143_torn,u143_unmatched,u143_full;
static unsigned u143_due,u143_group,u143_part=1000,u143_loglost;
static void drain143(void){
 for(unsigned i=0;i<NO;i++){
  volatile bank143*b=&u143_banks[i];unsigned epoch=b->epoch,end=b->seq,read=u143_read[i];
  if(epoch!=u143_epoch[i]){memset(u143_corr,0,sizeof(u143_corr));u143_epoch[i]=epoch;}
  if(end-read>NQ){u143_over+=end-read-NQ;read=end-NQ;memset(u143_corr,0,sizeof(u143_corr));}
  for(unsigned j=0;j<NQ && read!=end;j++){
   unsigned seq=read+1;event143 e=b->events[(seq-1)%NQ];read++;
   if(e.seq!=seq||b->events[(seq-1)%NQ].seq!=seq||b->epoch!=epoch){u143_torn++;memset(u143_corr,0,sizeof(u143_corr));continue;}
   unsigned s;for(s=0;s<8;s++)if(u143_corr[s].node==e.node&&u143_corr[s].q==e.q&&e.node)break;
   if(e.kind==2){if(s==8)for(s=0;s<8;s++)if(!u143_corr[s].node)break;
    if(s==8)u143_full++;else u143_corr[s]=(correlate143){e.q,e.node,e.ms};
   }else if(e.kind==3){if(s==8)u143_unmatched++;else {hist143_add(&u143_residence,e.ms-u143_corr[s].ms);u143_corr[s].node=0;}}
   else if(e.kind==4)for(s=0;s<8;s++)if(u143_corr[s].q==e.q)u143_corr[s].node=0;
  }u143_read[i]=read;
 }
}
static void snapshot143(unsigned n){
 memset(&u143_view,0,sizeof(u143_view));u143_view.t=n;u143_view.lost=u143_over+u143_torn;u143_view.logdrop=xiaotai_log_dropped();
 for(unsigned i=0;i<NO;i++){
  volatile bank143*b=&u143_banks[i];
  for(unsigned k=0;k<NC;k++)u143_view.c[k]+=b->c[k];
  for(unsigned k=1;k<NH;k++){for(unsigned j=0;j<NB;j++)u143_view.h[k].bin[j]+=b->h[k].bin[j];if(b->h[k].max>u143_view.h[k].max)u143_view.h[k].max=b->h[k].max;}
  for(unsigned j=0;j<NR;j++)u143_view.reject[i*NR+j]=b->reject[j];
 }
 u143_view.h[0]=u143_residence;u143_view.c[21]+=u143_full;u143_view.c[22]+=u143_unmatched;
 /* Attach only an earlier published pacer sample; never pretend a later
  * snapshot was state at rejection. Unknown age stays UINT_MAX. */
 for(unsigned j=0;j<NO*NR;j++)for(unsigned i=1;i<NO;i++){
  reject143*r=&u143_view.reject[j];volatile bank143*b=&u143_banks[i];unsigned t=b->p_ms;
  if(r->q&&r->q==b->queue&&r->t-t<0x80000000u){r->pn=b->pn;r->pb=b->pb;r->age=r->t-t;r->budget=b->budget;r->window=b->window;break;}
 }
}
#include "owner_physical143.inc"
void u143_poll(void){
 drain143();physical143_poll();unsigned n=clock143();enum {WORDS=sizeof(view143)/4,PARTS=(WORDS+7)/8};
 if((int32_t)(n-u143_due)>=0){
  if(u143_part<PARTS)u143_loglost+=PARTS-u143_part;snapshot143(n);u143_group++;u143_part=0;u143_due=n+5000;
  if(!xiaotai_log_try_write(2,"UP","XU143A approx=1 irq=unsupported unknown_owner=unknown over=%u torn=%u reg_failed=%u regs=%u,%u,%u epoch=%u,%u,%u\n",u143_over,u143_torn,atomic_load(&u143_reg_failed),u143_reg_calls[0],u143_reg_calls[1],u143_reg_calls[2],u143_epoch[0],u143_epoch[1],u143_epoch[2]))u143_loglost++;
 }
 if(u143_part<PARTS){unsigned v[8]={0},offset=u143_part*8,left=WORDS-offset;if(left>8)left=8;
  memcpy(v,((unsigned*)&u143_view)+offset,left*4);
  if(!xiaotai_log_try_write(2,"UP","XU143 g=%u p=%u l=%u v=%u,%u,%u,%u,%u,%u,%u,%u\n",u143_group,u143_part,u143_loglost,v[0],v[1],v[2],v[3],v[4],v[5],v[6],v[7]))u143_loglost++;u143_part++;
 }
}
