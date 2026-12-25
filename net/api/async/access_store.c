// SPDX-License-Identifier: MIT
#include "access_store.h"
#include "xiaotai/port/os.h"
#include <errno.h>
#include <stdatomic.h>
#include <string.h>

/* A terminal has at most four presented invitations plus in-flight rejection
 * and dial operations. Never evict a live invitation to admit another one. */
enum { CAPACITY=16 };
typedef struct {
    uint64_t owner, serial;
    uint32_t epoch;
    int64_t expires;
    XtSessionKind kind;
    char room[128];
    XtTransportSecret secret;
} Slot;
static Slot slots[CAPACITY];
static uint64_t sequence;
static atomic_flag busy=ATOMIC_FLAG_INIT;

/* Service workers only. Never called by a transport callback or the business
 * owner. A critical section copies values only, without I/O or allocations. */
static void lock(void) { while (atomic_flag_test_and_set(&busy)) xiaotai_delay_ms(1); }
static void unlock(void) { atomic_flag_clear(&busy); }
void xt_secret_clear(XtTransportSecret *secret)
{
    volatile unsigned char *p=(volatile unsigned char *)secret;
    for (size_t i=0;i<sizeof(*secret);++i) p[i]=0;
}
static void clear(Slot *s)
{
    xt_secret_clear(&s->secret);
    memset(s->room,0,sizeof(s->room));
    s->owner=s->serial=s->epoch=0;
    s->expires=0;
}
void xt_access_revoke(uint64_t owner)
{
    lock();
    for (unsigned i=0;i<CAPACITY;++i)
        if (slots[i].owner==owner) clear(&slots[i]);
    unlock();
}
void xt_access_revoke_room(uint64_t owner,XtSessionKind kind,const char *room)
{
    lock();
    for (unsigned i=0;i<CAPACITY;++i) {
        Slot *s=&slots[i];
        if (s->owner==owner && s->kind==kind && !strcmp(s->room,room)) clear(s);
    }
    unlock();
}
int xt_access_issue(uint64_t owner,uint32_t epoch,XtSessionKind kind,const char *room,
                    const XtTransportSecret *in,XtAccessRef *ref)
{
    if (!ref) return -EINVAL;
    *ref=(XtAccessRef){0};
    if (!owner || !in || !room || strlen(room)>=sizeof(slots[0].room)) return -EINVAL;
    int64_t now=xiaotai_time_us();
    lock();
    Slot *free_slot=NULL,*prior=NULL;
    for (unsigned i=0;i<CAPACITY;++i) {
        Slot *s=&slots[i];
        if (s->owner && s->expires<=now) clear(s);
        if (!s->owner) { if (!free_slot) free_slot=s; continue; }
        if (s->owner!=owner || s->kind!=kind) continue;
        if (kind==XT_W_WECHAT) {
            /* Duplicated indications for the same invitation are idempotent. */
            if (s->epoch==epoch && !strcmp(s->room,room)) {
                *ref=(XtAccessRef){.opaque={owner,s->serial}};
                unlock();
                return 0;
            }
        } else prior=s;
    }
    Slot *s=prior?prior:free_slot;
    if (!s || sequence==UINT64_MAX) { unlock(); return -ENOSPC; }
    if (prior) clear(s);
    s->owner=owner;
    s->epoch=epoch;
    s->serial=++sequence;
    s->kind=kind;
    s->expires=now+120000000;
    memcpy(s->room,room,strlen(room)+1);
    s->secret=*in;
    *ref=(XtAccessRef){.opaque={owner,s->serial}};
    unlock();
    return 0;
}
int xt_access_take(uint32_t epoch,XtAccessRef ref,XtSessionKind kind,const char *room,
                   XtTransportSecret *out)
{
    if (!out) return -EINVAL;
    xt_secret_clear(out);
    if (!ref.opaque[0] || !ref.opaque[1] || !room) return -ESTALE;
    int rc=-ESTALE;
    lock();
    for (unsigned i=0;i<CAPACITY;++i) {
        Slot *s=&slots[i];
        if (s->owner!=ref.opaque[0] || s->serial!=ref.opaque[1]) continue;
        if (s->expires<=xiaotai_time_us()) clear(s);
        else if (s->epoch==epoch && s->kind==kind && !strcmp(s->room,room)) {
            *out=s->secret;
            clear(s);
            rc=0;
        }
        break;
    }
    unlock();
    return rc;
}
