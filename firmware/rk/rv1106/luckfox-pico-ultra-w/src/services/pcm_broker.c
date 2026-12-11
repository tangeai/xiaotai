/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include "app_pcm_broker.h"
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <time.h>

enum { CONSUMER_COUNT=2 };
typedef struct {
    atomic_uint request; /* generation and low-bit permission, one atomic cut */
    unsigned installed_request;
    uint64_t enabled_after_ns;
    Rv1106PcmObserver observer;
    void *context;
} PcmConsumer;
static struct {
    pthread_mutex_t control_lock,callback_lock;
    PcmConsumer slots[CONSUMER_COUNT];
    int attached;
} broker={.control_lock=PTHREAD_MUTEX_INITIALIZER,
          .callback_lock=PTHREAD_MUTEX_INITIALIZER};

static unsigned request_change(PcmConsumer *slot,int enabled) {
    unsigned before=atomic_load(&slot->request),after;
    do { after=((before&~1u)+2u)|(unsigned)enabled; }
    while(!atomic_compare_exchange_weak(&slot->request,&before,after));
    return after;
}
/* Slot fields require either control_lock (writers serialized) or
 * callback_lock. Permission is also checked at each delivery boundary. */
static int permitted(const PcmConsumer *slot) {
    unsigned request=atomic_load(&slot->request);
    return (request&1u) && request==slot->installed_request && slot->observer;
}
static void dispatch(void *unused,const Rv1106PcmFrame *frame) {
    (void)unused;if(!frame)return;
    pthread_mutex_lock(&broker.callback_lock);
    for(unsigned i=0;i<CONSUMER_COUNT;++i) {
        PcmConsumer *slot=&broker.slots[i];
        if(permitted(slot) && (!frame->sample_count ||
           frame->monotonic_ns>=slot->enabled_after_ns))
            slot->observer(slot->context,frame);
    }
    pthread_mutex_unlock(&broker.callback_lock);
}
/* Never call platform enable/disable while holding callback_lock: the
 * platform may synchronously deliver a state event, or wait for dispatch. */
static int reconcile(void) {
    int needed=0;
    for(unsigned i=0;i<CONSUMER_COUNT;++i)needed|=permitted(&broker.slots[i]);
    if(needed==broker.attached)return 0;
    int result=rv1106_media_listen_set(needed,needed?dispatch:NULL,NULL);
    if(!result)broker.attached=needed;
    else if(!needed)broker.attached=0; /* force a later enable to reattach */
    return result;
}
int app_pcm_broker_set(AppPcmConsumer consumer,int enabled,
                       Rv1106PcmObserver observer,void *context) {
    if((unsigned)consumer>=CONSUMER_COUNT || (enabled!=0&&enabled!=1) ||
       (enabled&&!observer))return -EINVAL;
    uint64_t after_ns=0;
    if(enabled) {
        struct timespec now;
        if(clock_gettime(CLOCK_MONOTONIC,&now))return -errno;
        after_ns=(uint64_t)now.tv_sec*UINT64_C(1000000000)+(uint64_t)now.tv_nsec;
    }
    PcmConsumer *slot=&broker.slots[consumer];
    unsigned request=request_change(slot,enabled);
    pthread_mutex_lock(&broker.control_lock);
    pthread_mutex_lock(&broker.callback_lock);
    /* Acquiring callback_lock also drains an old in-flight callback when this
     * request was superseded before obtaining control_lock. */
    if(atomic_load(&slot->request)!=request) {
        pthread_mutex_unlock(&broker.callback_lock);
        pthread_mutex_unlock(&broker.control_lock);return -ECANCELED;
    }
    slot->observer=enabled?observer:NULL;slot->context=enabled?context:NULL;
    slot->installed_request=request;slot->enabled_after_ns=after_ns;
    pthread_mutex_unlock(&broker.callback_lock);
    int result=reconcile();
    if(result && enabled) {
        unsigned expected=request;
        /* Revoke only this failed subscription, never a newer user request. */
        (void)atomic_compare_exchange_strong(&slot->request,&expected,
                                             (request&~1u)+2u);
    }
    if(result || atomic_load(&slot->request)!=request) {
        pthread_mutex_lock(&broker.callback_lock);
        if(slot->installed_request==request){slot->observer=NULL;slot->context=NULL;}
        pthread_mutex_unlock(&broker.callback_lock);
        if(!result)result=-ECANCELED;
        (void)reconcile();
    }
    pthread_mutex_unlock(&broker.control_lock);return result;
}
