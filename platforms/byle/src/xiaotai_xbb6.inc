/* Task-only probes. Monotonic totals survive session boundaries. The existing
 * summary bank owns the trace, so hot paths never touch its lock or UART. */
#include <stdatomic.h>
#include <stdint.h>
extern unsigned br28_service_count(unsigned);
#ifdef XIAOTAI_LEAN205
enum { X6_CAP=8, X6_FIELDS=22 };
#elif ((XIAOTAI_DIAG_PROFILE >= 191 && XIAOTAI_DIAG_PROFILE <= 209))
enum { X6_CAP=74, X6_FIELDS=22 };
#elif XIAOTAI_DIAG_PROFILE == 190
enum { X6_CAP=80, X6_FIELDS=22 };
#elif XIAOTAI_DIAG_PROFILE == 189
enum { X6_CAP=88, X6_FIELDS=22 };
#else
enum { X6_CAP=120, X6_FIELDS=22 };
#endif
typedef struct { unsigned ms; uint16_t v[X6_FIELDS]; } x6_row;
static struct {
    atomic_uint loops,last,gap,starts,ends,tx_ms,tx_max,errors,paused;
} x6;
#define X6_LOAD(f) atomic_load_explicit(&x6.f,memory_order_relaxed)
#define X6_ADD(f,n) atomic_fetch_add_explicit(&x6.f,n,memory_order_relaxed)
#define X6_SWAP(f,n) atomic_exchange_explicit(&x6.f,n,memory_order_relaxed)
static void x6_peak(atomic_uint *p,unsigned n)
{
    unsigned old=atomic_load_explicit(p,memory_order_relaxed);
    if(n>old) (void)atomic_compare_exchange_strong_explicit(p,&old,n,
                    memory_order_relaxed,memory_order_relaxed);
}
#if XBB7_ENABLED
static void x7_loop(unsigned now);
#endif
void xbb6_work(unsigned now)
{
    /* hp_work also sees ADC/DAC returns. Only count RTC loop completions. */
    const char *name=os_current_task();
    if(!now || !name || strncmp(name,"rtc_thread",10))return;
    unsigned prev=X6_SWAP(last,now);
    if(prev && now-prev<0x80000000U)x6_peak(&x6.gap,now-prev);
    X6_ADD(loops,1);
#if XBB7_ENABLED
    x7_loop(now);
#endif
}
void xbb6_tx_begin(void){X6_ADD(starts,1);}
void xbb6_tx_end(unsigned elapsed,unsigned failed)
{
    X6_ADD(tx_ms,elapsed);
    if(failed)X6_ADD(errors,1);
    x6_peak(&x6.tx_max,elapsed);
    X6_ADD(ends,1);
}
void xbb6_gate(unsigned paused){if(paused)X6_ADD(paused,1);}
static uint16_t x6_time(unsigned ms){return ms>=65535U?65535U:(uint16_t)ms;}
static void x6_sample(x6_row *p,unsigned at,unsigned ms)
{
    /* TgSysAdpt/src/br28_wifi_output.inc, S_RX_OFFER .. S_RX_DQ,
     * S_RX_LO_MAX, S_ICE_COUNT .. S_CB_LONG. */
    static const unsigned char ids[]={5,6,7,8,9,26,20,21,22,23,24,25};
    p->ms=ms;
    for(unsigned i=0;i<sizeof(ids);++i){
        unsigned n=br28_service_count(ids[i]);
        p->v[i]=(i==5 || i==7 || i==10)?x6_time(n):(uint16_t)n;
    }
    p->v[12]=X6_LOAD(loops);
    p->v[13]=x6_time(X6_SWAP(gap,0));
    unsigned last=X6_LOAD(last),now=jiffies_msec();
    p->v[14]=last?x6_time(now-last):65535U;
    p->v[15]=X6_LOAD(starts); p->v[16]=X6_LOAD(ends);
    p->v[17]=X6_LOAD(tx_ms); p->v[18]=x6_time(X6_SWAP(tx_max,0));
    p->v[19]=X6_LOAD(errors); p->v[20]=X6_LOAD(paused);
    p->v[21]=x6_time(now-at);
}
