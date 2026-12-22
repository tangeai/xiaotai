/* Optional transport service counters. No task, queue, sleep or IRQ hook. */
#include <stdatomic.h>
#include <stddef.h>
#include "generic/jiffies.h"
#include "lwip/err.h"

enum { S_TX_CALL,S_TX_OK,S_TX_BUSY,S_TX_BAD,S_TX_REENTER,
       S_RX_OFFER,S_RX_POST,S_RX_FULL,S_RX_ERROR,S_RX_DQ,S_RX_MISS,
       S_TRACK_FULL,S_TRACK_BUSY,S_RX_MAX,S_RX_5,S_RX_20,S_RX_50,S_RX_200,
       S_RX_OVER200,S_WRAP,S_ICE_COUNT,S_ICE_MAX,S_ICE_LONG,
       S_CB_COUNT,S_CB_MAX,S_CB_LONG,S_RX_LO_MAX,S_COUNT=32 };
static atomic_uint s_service_count[S_COUNT];
static void service_inc(unsigned k) {
    if (atomic_fetch_add_explicit(&s_service_count[k],1,memory_order_relaxed)==~0u)
        atomic_store_explicit(&s_service_count[S_WRAP],1,memory_order_relaxed);
}
static void service_max(unsigned k,unsigned v) {
    /* All maxima are advisory observations: one CAS, never a retry loop. */
    unsigned old=atomic_load_explicit(&s_service_count[k],memory_order_relaxed);
    if (v>old && !atomic_compare_exchange_strong_explicit(&s_service_count[k],&old,v,
                    memory_order_relaxed,memory_order_relaxed) && old<v)
        service_inc(S_TRACK_BUSY);
}
void br28_service_note(unsigned k,unsigned elapsed) {
    if (k==0) {service_inc(S_ICE_COUNT);service_max(S_ICE_MAX,elapsed);
        if (elapsed>=100) service_inc(S_ICE_LONG);}
    if (k==1) {service_inc(S_CB_COUNT);service_max(S_CB_MAX,elapsed);
        if (elapsed>=100) service_inc(S_CB_LONG);}
}
unsigned br28_service_count(unsigned k) {
    return k<S_COUNT?atomic_load_explicit(&s_service_count[k],memory_order_relaxed):0;
}

/* Fixed association table. Timed bounds bracket sys_mbox_trypost, including a
 * consumer that dequeues before post returns. No timing record owns a netbuf.
 * The histogram is the conservative BEFORE-post -> dequeue upper bound;
 * a separate lower bound uses AFTER-post, clamped to zero for racing dequeue. */
typedef struct { void *conn,*packet; unsigned before,after,dq,state; } service_rx;
static service_rx s_service_rx[24];
static atomic_uint s_service_rx_busy;
static int service_rx_lock(void) {
    if (atomic_exchange_explicit(&s_service_rx_busy,1,memory_order_acquire)) {
        service_inc(S_TRACK_BUSY);return 0;
    }
    return 1;
}
static void service_rx_unlock(void) {
    atomic_store_explicit(&s_service_rx_busy,0,memory_order_release);
}
static void service_rx_finish(service_rx *r) {
    if (r->state!=3U) return;
    unsigned hi=r->dq-r->before;
    unsigned lo=(int)(r->dq-r->after)>0?r->dq-r->after:0;
    if (hi<0x80000000u) {
        service_max(S_RX_MAX,hi);service_max(S_RX_LO_MAX,lo);
        service_inc(hi<=5?S_RX_5:hi<=20?S_RX_20:hi<=50?S_RX_50:
                    hi<=200?S_RX_200:S_RX_OVER200);
    } else service_inc(S_RX_MISS);
    r->packet=NULL;
}
void br28_rx_offer(void *conn,void *packet) {
    service_inc(S_RX_OFFER);
    if (!service_rx_lock()) return;
    for (unsigned i=0;i<24;i++) if (!s_service_rx[i].packet) {
        service_rx *r=&s_service_rx[i];r->conn=conn;r->packet=packet;
        r->before=jiffies_msec();r->state=0;service_rx_unlock();return;
    }
    service_inc(S_TRACK_FULL);service_rx_unlock();
}
void br28_rx_post(void *conn,void *packet,int rc) {
    service_inc(rc==0?S_RX_POST:rc==ERR_MEM?S_RX_FULL:S_RX_ERROR);
    if (!service_rx_lock()) return;
    for (unsigned i=0;i<24;i++) if (s_service_rx[i].conn==conn && s_service_rx[i].packet==packet) {
        service_rx *r=&s_service_rx[i];
        if (rc) r->packet=NULL;
        else {r->after=jiffies_msec();r->state|=1U;service_rx_finish(r);}
        break;
    }
    service_rx_unlock();
}
void br28_rx_dq(void *conn,void **packet,unsigned rc) {
    if (rc==~0u) return;
    service_inc(S_RX_DQ);
    if (!packet || !*packet) {service_inc(S_RX_MISS);return;}
    if (!service_rx_lock()) return;
    for (unsigned i=0;i<24;i++) if (s_service_rx[i].conn==conn && s_service_rx[i].packet==*packet) {
        service_rx *r=&s_service_rx[i];r->dq=jiffies_msec();r->state|=2U;
        service_rx_finish(r);service_rx_unlock();return;
    }
    service_inc(S_RX_MISS);service_rx_unlock();
}
void br28_rx_release(void *packet) {
    if (!service_rx_lock()) return;
    for (unsigned i=0;i<24;i++) if (s_service_rx[i].packet==packet && s_service_rx[i].state!=2U)
        s_service_rx[i].packet=NULL;
    service_rx_unlock();
}
void br28_rx_conn_free(void *conn) {
    if (!service_rx_lock()) return;
    for (unsigned i=0;i<24;i++) if (s_service_rx[i].conn==conn) s_service_rx[i].packet=NULL;
    service_rx_unlock();
}
