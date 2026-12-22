/* Port-only observation. Disable this macro AND relink via the supplied wrapper.
 * No counters influence admission or media. Wall ms include preemption.
 * RTC owns its lane; control task snapshots are approximate, labelled approx=1.
 */
#include "tx157_config.h"
#if XIAOTAI_TX157_OBSERVE
/* Each lane is a PHYSICAL SLOT's cumulative history, across owners.
 * owner/epoch do not turn those totals into per-connection statistics.
 * All scalars shared with control are atomic. Multi-field rows remain approx.
 * Lane ownership serializes writers; release/acquire transfers that writer.
 */
#define TX158_GET(x) atomic_load_explicit(&(x),memory_order_relaxed)
#define TX158_SET(x,v) atomic_store_explicit(&(x),(v),memory_order_relaxed)
#define TX158_ADD(x,v) TX158_SET(x,TX158_GET(x)+(v))
enum { TX157_LANES=4, TX157_BINS=8 };
typedef struct {atomic_uint bin[TX157_BINS],n,max,last;} tx157_hist;
static struct {
    atomic_uintptr_t owner;
    atomic_uint active,epoch,start[3],calls,rc[8],err11,err5;
    tx157_hist wait,call;
    atomic_uint pn,pb,peak,full,defer,negative;
} tx157_lane[TX157_LANES];
static atomic_uint tx157_busy,tx157_lib3,tx157_unknown,tx157_driver[8];
static unsigned tx157_due,tx157_seq,tx157_lost,tx157_busy_prev,tx157_lib3_prev,tx157_at,tx157_part=100;
extern int errno; /* SDK global errno: diagnostic snapshot, can be overwritten */
static unsigned tx157_rcbin(int rc){return rc>=0?0:rc==-1?1:rc==-3?2:rc==-5?3:rc==-11?4:rc==-4103?5:rc==-12?6:7;}
static int tx157_index(unsigned create) {
    uintptr_t me=task143();if(!me||!in_task143())return -1;
    for(unsigned i=0;i<TX157_LANES;i++)if(atomic_load(&tx157_lane[i].owner)==me)return i;
    if(create)for(unsigned i=0;i<TX157_LANES;i++) {
        __typeof__(atomic_load(&tx157_lane[i].owner)+0U) zero=0;
        if(atomic_compare_exchange_strong(&tx157_lane[i].owner,&zero,me)) {
            TX158_SET(tx157_lane[i].active,0);TX158_ADD(tx157_lane[i].epoch,1);return i;
        }
    }
    if(create)atomic_fetch_add(&tx157_unknown,1);
    return -1;
}
static void tx157_hist_add(tx157_hist *h,unsigned ms) {
    unsigned b=ms<1?0:ms<2?1:ms<5?2:ms<10?3:ms<25?4:ms<50?5:ms<100?6:7;
    TX158_ADD(h->bin[b],1);TX158_ADD(h->n,1);TX158_SET(h->last,ms);
    if(ms>TX158_GET(h->max))TX158_SET(h->max,ms);
}
void tx157_send_begin(void) {int i=tx157_index(1);if(i>=0)TX158_SET(tx157_lane[i].active,1);}
void tx157_begin(unsigned k) {
    int i=tx157_index(0);if(i>=0&&k<2&&TX158_GET(tx157_lane[i].active))TX158_SET(tx157_lane[i].start[k],clock143());
}
void tx157_end(unsigned k) {
    int i=tx157_index(0);if(i>=0&&k<2&&TX158_GET(tx157_lane[i].active))
        tx157_hist_add(k?&tx157_lane[i].call:&tx157_lane[i].wait,clock143()-TX158_GET(tx157_lane[i].start[k]));
}
void tx157_send_end(int rc) {
    int saved=errno,i=tx157_index(0);if(i<0)return;
    TX158_ADD(tx157_lane[i].calls,1);TX158_ADD(tx157_lane[i].rc[tx157_rcbin(rc)],1);
    if(rc<0){TX158_ADD(tx157_lane[i].err11,saved==11);TX158_ADD(tx157_lane[i].err5,saved==5);}
    TX158_SET(tx157_lane[i].active,0);
}
void tx157_busy_event(void){atomic_fetch_add(&tx157_busy,1);}
void tx157_driver_rc(int rc){atomic_fetch_add(&tx157_driver[tx157_rcbin(rc)],1);}
void tx157_audio_rc(int rc){if(rc==-3)atomic_fetch_add(&tx157_lib3,1);}
void tx157_pacer(unsigned pn,unsigned pb,int rc) {
    int i=tx157_index(1);if(i<0)return;
    TX158_SET(tx157_lane[i].pn,pn);TX158_SET(tx157_lane[i].pb,pb);
    if(pn>TX158_GET(tx157_lane[i].peak))TX158_SET(tx157_lane[i].peak,pn);
    TX158_ADD(tx157_lane[i].negative,rc<0);TX158_ADD(tx157_lane[i].defer,rc==-4096);
}
void tx157_release(void) {
    int i=tx157_index(0);if(i>=0){TX158_SET(tx157_lane[i].active,0);atomic_store(&tx157_lane[i].owner,0);}
}
static void tx157_hist_line(unsigned lane,const char *kind,const tx157_hist *p) {
    if(!xiaotai_log_try_write(2,"TX","XTX158 seq=%u lane=%u %s n=%u last=%u max=%u b=%u,%u,%u,%u,%u,%u,%u,%u lost=%u\n",
        tx157_seq,lane,kind,TX158_GET(p->n),TX158_GET(p->last),TX158_GET(p->max),TX158_GET(p->bin[0]),TX158_GET(p->bin[1]),TX158_GET(p->bin[2]),TX158_GET(p->bin[3]),TX158_GET(p->bin[4]),TX158_GET(p->bin[5]),TX158_GET(p->bin[6]),TX158_GET(p->bin[7]),tx157_lost))tx157_lost++;
}
void tx157_poll(void) {
    unsigned now=clock143();
    /* Single logger slot: publish at most ONE line per control maintenance tick.
     * Rows are live approximate samples with seq, not consistent snapshots.
     * lost = logger rejections only, unknown = unregistered attempts.
     * Neither can reconstruct -3. Visible dlib3 underreports if summaries drop;
     * use cumulative lib3 differences between TWO successful same-boot rows.
     * drv/socket/Txbusy/lib3 are distinct layers, never additive. */
    if((int32_t)(now-tx157_due)<0) {
        if(tx157_part>=TX157_LANES*3U)return;
        unsigned i=tx157_part/3U,part=tx157_part++%3U;
        if(!TX158_GET(tx157_lane[i].calls))return;
        if(part==1){tx157_hist_line(i,"WAIT",&tx157_lane[i].wait);return;}
        if(part==2){tx157_hist_line(i,"CALL",&tx157_lane[i].call);return;}
        if(!xiaotai_log_try_write(2,"TX","XTX158 seq=%u lane=%u e=%u owner=%x calls=%u rc=%u,%u,%u,%u,%u,%u,%u,%u errno11=%u errno5=%u pn=%u pb=%u peak=%u neg=%u defer=%u lost=%u\n",
            tx157_seq,i,TX158_GET(tx157_lane[i].epoch),(unsigned)atomic_load(&tx157_lane[i].owner),TX158_GET(tx157_lane[i].calls),
            TX158_GET(tx157_lane[i].rc[0]),TX158_GET(tx157_lane[i].rc[1]),TX158_GET(tx157_lane[i].rc[2]),TX158_GET(tx157_lane[i].rc[3]),TX158_GET(tx157_lane[i].rc[4]),TX158_GET(tx157_lane[i].rc[5]),TX158_GET(tx157_lane[i].rc[6]),TX158_GET(tx157_lane[i].rc[7]),
            TX158_GET(tx157_lane[i].err11),TX158_GET(tx157_lane[i].err5),TX158_GET(tx157_lane[i].pn),TX158_GET(tx157_lane[i].pb),TX158_GET(tx157_lane[i].peak),TX158_GET(tx157_lane[i].negative),TX158_GET(tx157_lane[i].defer),tx157_lost))tx157_lost++;
        return;
    }
    tx157_part=0;
    unsigned span=now-tx157_at;tx157_at=now;tx157_due=now+1000;tx157_seq++;
    unsigned busy=atomic_load(&tx157_busy),lib3=atomic_load(&tx157_lib3);
    if(!xiaotai_log_try_write(2,"TX","XTX158 seq=%u at=%u span=%u approx=1 busy=%u dbusy=%u lib3=%u dlib3=%u unknown=%u drv=%u,%u,%u,%u,%u,%u,%u,%u lost=%u\n",
        tx157_seq,now,span,busy,busy-tx157_busy_prev,lib3,lib3-tx157_lib3_prev,atomic_load(&tx157_unknown),
        atomic_load(&tx157_driver[0]),atomic_load(&tx157_driver[1]),atomic_load(&tx157_driver[2]),atomic_load(&tx157_driver[3]),
        atomic_load(&tx157_driver[4]),atomic_load(&tx157_driver[5]),atomic_load(&tx157_driver[6]),atomic_load(&tx157_driver[7]),tx157_lost))tx157_lost++;
    tx157_busy_prev=busy;tx157_lib3_prev=lib3;
}
#else
static void tx157_release(void) {}
static void tx157_poll(void) {}
#endif
