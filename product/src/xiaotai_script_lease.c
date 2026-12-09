#include "xiaotai_script_lease.h"
#include <string.h>

enum { SLOT_FREE, SLOT_QUEUED, SLOT_RUNNING, SLOT_READY, SLOT_RETIRED, SLOT_DRAINING };
enum { SLOT_STATE_MASK=7, SLOT_TAG_INCREMENT=8 };

static bool valid_lease(script_lease_t lease)
{
    return lease.slot<SCRIPT_LEASE_SLOTS && lease.tag && !(lease.tag&SLOT_STATE_MASK);
}

static bool same_scope(script_frame_scope_t a,script_frame_scope_t b)
{
    return a.sequence==b.sequence && a.entry==b.entry &&
        a.package==b.package && a.session==b.session;
}

static bool same_authority(const lua_app_input_t *a,const lua_app_input_t *b)
{
    return a->authorized==b->authorized && a->intent==b->intent && a->consent==b->consent &&
        a->layout_epoch==b->layout_epoch && a->lifecycle==b->lifecycle &&
        a->invite==b->invite && a->session==b->session && a->receipt==b->receipt &&
        a->receipt_status==b->receipt_status && a->gesture==b->gesture &&
        a->x==b->x && a->y==b->y && a->key==b->key && a->platform_event==b->platform_event;
}

void script_lease_init(script_lease_pool_t *pool,script_lease_slot_t slots[SCRIPT_LEASE_SLOTS])
{
    for (unsigned i=0;i<SCRIPT_LEASE_SLOTS;++i)
        atomic_init(&pool->slots[i],SLOT_FREE);
    pool->buffers=slots;
    pool->active=(script_lease_t){0};
    pool->serial=0;
}

bool script_lease_submit_preferred(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_frame_scope_t scope,const lua_app_input_t *input,uint64_t now,
    const lua_app_checkpoint_t *committed,const int32_t words[LUA_APP_SAVE_WORDS],
    unsigned preferred_slot,script_lease_t *lease)
{
    if (pool->active.tag && atomic_load(&pool->slots[pool->active.slot])!=SLOT_FREE)
        return false;
    if (pool->serial>UINT32_MAX-SLOT_TAG_INCREMENT || now>UINT64_MAX-SCRIPT_PUBLISH_US)
        return false;
    const unsigned first=preferred_slot<SCRIPT_LEASE_SLOTS?preferred_slot:0;
    const unsigned order[SCRIPT_LEASE_SLOTS]={first,first^1U};
    /* Prefer a free slot that already holds a warm open Lua VM (checking
     * preferred_slot first) so a recently retired cold slot does not thrash. */
    unsigned chosen=SCRIPT_LEASE_SLOTS;
    for (unsigned pass=0;pass<2 && chosen==SCRIPT_LEASE_SLOTS;++pass) {
        for (unsigned k=0;k<SCRIPT_LEASE_SLOTS;++k) {
            const unsigned i=order[k];
            if (atomic_load(&pool->slots[i])!=SLOT_FREE) continue;
            if (pass==0 && !pool->buffers[i].engine.lua.vm) continue;
            chosen=i;
            break;
        }
    }
    if (chosen==SCRIPT_LEASE_SLOTS) return false;
    const uint64_t deadline=now+SCRIPT_PUBLISH_US;
    if (!script_checkpoint_offer(pending,scope,input,deadline)) return false;
    script_lease_slot_t *slot=&pool->buffers[chosen];
    slot->scope=scope;
    slot->input=pending->input;
    memcpy(slot->names,pending->names,sizeof(slot->names));
    slot->input.names=input->names?(const char (*)[32])slot->names:NULL;
    slot->snapshot=*committed;
    memcpy(slot->words,words,sizeof(slot->words));
    slot->deadline=deadline;
    slot->result=LUA_APP_INVALID;
    slot->timing=(script_frame_timing_t){0};
    slot->proposal=(lua_app_checkpoint_t){0};
    slot->frame=(lua_app_frame_t){0};
    pool->serial+=SLOT_TAG_INCREMENT;
    *lease=pool->active=(script_lease_t){pool->serial,chosen};
    atomic_store(&pool->slots[chosen],lease->tag|SLOT_QUEUED);
    return true;
}

bool script_lease_submit(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_frame_scope_t scope,const lua_app_input_t *input,uint64_t now,
    const lua_app_checkpoint_t *committed,const int32_t words[LUA_APP_SAVE_WORDS],
    script_lease_t *lease)
{
    return script_lease_submit_preferred(pool,pending,scope,input,now,committed,words,0,lease);
}

script_lease_slot_t *script_lease_claim(script_lease_pool_t *pool,script_lease_t lease)
{
    if (!valid_lease(lease)) return NULL;
    unsigned expected=lease.tag|SLOT_QUEUED;
    if (!atomic_compare_exchange_strong(&pool->slots[lease.slot],&expected,lease.tag|SLOT_RUNNING))
        return NULL;
    return &pool->buffers[lease.slot];
}

bool script_lease_worker_revoked(const script_lease_pool_t *pool,script_lease_t lease)
{
    return !valid_lease(lease) ||
        atomic_load(&pool->slots[lease.slot])!=(lease.tag|SLOT_RUNNING);
}

void script_lease_worker_finish(script_lease_pool_t *pool,script_lease_t lease)
{
    if (!valid_lease(lease)) return;
    atomic_uint *control=&pool->slots[lease.slot];
    unsigned expected=lease.tag|SLOT_RUNNING;
    if (atomic_compare_exchange_strong(control,&expected,lease.tag|SLOT_READY)) return;
    if (expected!=(lease.tag|SLOT_RETIRED) && expected!=(lease.tag|SLOT_DRAINING)) return;
    /* Each saved tag has exactly one worker owner. Nothing may access the
     * engine through this lease after the release store. */
    script_engine_close(&pool->buffers[lease.slot].engine);
    atomic_store(control,SLOT_FREE);
}

script_lease_result_t script_lease_receive(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_lease_t lease,script_frame_scope_t live,const lua_app_input_t *authority,uint64_t now,
    lua_app_checkpoint_t *committed,lua_app_frame_t *effects)
{
    if (!valid_lease(lease) || pool->active.tag!=lease.tag || pool->active.slot!=lease.slot)
        return SCRIPT_LEASE_REJECTED;
    atomic_uint *control=&pool->slots[lease.slot];
    script_lease_slot_t *slot=&pool->buffers[lease.slot];
    unsigned value=atomic_load(control);
    unsigned stage=value&SLOT_STATE_MASK;
    if (value!=(lease.tag|stage) || stage==SLOT_DRAINING) return SCRIPT_LEASE_BUSY;

    const bool expired=now>=script_frame_commit_deadline(slot->deadline);
    const bool current=same_scope(slot->scope,live) && same_authority(&slot->input,authority);
    if (!expired && current && stage!=SLOT_READY) return SCRIPT_LEASE_PENDING;

    bool committed_once=false;
    if (stage==SLOT_READY && !expired && current && slot->result==LUA_APP_OK &&
        slot->timing.has_cpu && slot->timing.cpu_us<=SCRIPT_WORK_CPU_US &&
        !(slot->frame.send && slot->frame.request.ticket)) {
        committed_once=script_checkpoint_commit(pending,slot->scope,live,now,
                                                &slot->proposal,committed,&slot->frame);
        if (committed_once) *effects=slot->frame;
    }
    if (!committed_once) (void)script_checkpoint_discard_unsent(pending,slot->scope);

    /* Only QUEUED -> RUNNING -> READY can race this UI owner. Match the
     * token and retry the CAS without ever reopening a fenced slot. */
    unsigned next;
    do {
        stage=value&SLOT_STATE_MASK;
        next=SLOT_FREE;
        if (stage==SLOT_RUNNING) {
            const unsigned other=atomic_load(&pool->slots[lease.slot^1U])&SLOT_STATE_MASK;
            next=lease.tag|(other==SLOT_RETIRED?SLOT_DRAINING:SLOT_RETIRED);
        }
    } while (!atomic_compare_exchange_strong(control,&value,next));
    if ((next&SLOT_STATE_MASK)!=SLOT_DRAINING) pool->active=(script_lease_t){0};
    if (committed_once) return SCRIPT_LEASE_COMMITTED;
    /* Expiry is explicit even for a READY result. The caller has no proof
     * here that a late proposal may be discarded while silently continuing. */
    return expired?SCRIPT_LEASE_EXPIRED_UNCOMMITTED:SCRIPT_LEASE_REJECTED;
}

bool script_lease_has_free_slot(const script_lease_pool_t *pool)
{
    if (pool->active.tag && atomic_load(&pool->slots[pool->active.slot])!=SLOT_FREE)
        return false;
    for (unsigned i=0;i<SCRIPT_LEASE_SLOTS;++i)
        if (atomic_load(&pool->slots[i])==SLOT_FREE) return true;
    return false;
}

bool script_lease_is_active(const script_lease_pool_t *pool)
{
    return valid_lease(pool->active) && atomic_load(&pool->slots[pool->active.slot])!=SLOT_FREE;
}

bool script_lease_retire_active(script_lease_pool_t *pool,script_checkpoint_pending_t *pending)
{
    const script_lease_t lease=pool->active;
    if (!valid_lease(lease)) return false;
    atomic_uint *control=&pool->slots[lease.slot];
    unsigned value=atomic_load(control);
    unsigned stage=value&SLOT_STATE_MASK;
    if (value!=(lease.tag|stage)) {
        if (value==SLOT_FREE) pool->active=(script_lease_t){0};
        return false;
    }
    if (pending)
        (void)script_checkpoint_discard_unsent(pending,pool->buffers[lease.slot].scope);
    if (stage==SLOT_DRAINING) return true;
    unsigned next;
    do {
        stage=value&SLOT_STATE_MASK;
        next=SLOT_FREE;
        if (stage==SLOT_RUNNING) {
            const unsigned other=atomic_load(&pool->slots[lease.slot^1U])&SLOT_STATE_MASK;
            next=lease.tag|(other==SLOT_RETIRED?SLOT_DRAINING:SLOT_RETIRED);
        }
    } while (!atomic_compare_exchange_strong(control,&value,next));
    if ((next&SLOT_STATE_MASK)!=SLOT_DRAINING) pool->active=(script_lease_t){0};
    return true;
}

bool script_lease_submit_render(script_lease_pool_t *pool,script_frame_scope_t scope,
    const lua_app_input_t *input,uint64_t deadline,const lua_app_checkpoint_t *committed,
    script_lease_t *lease)
{
    if (pool->active.tag && atomic_load(&pool->slots[pool->active.slot])!=SLOT_FREE)
        return false;
    if (pool->serial>UINT32_MAX-SLOT_TAG_INCREMENT)
        return false;
    for (unsigned i=0;i<SCRIPT_LEASE_SLOTS;++i) {
        if (atomic_load(&pool->slots[i])!=SLOT_FREE) continue;
        script_lease_slot_t *slot=&pool->buffers[i];
        slot->scope=scope;
        slot->input=*input;
        if (input->names && input->contacts) {
            const unsigned cap=sizeof(slot->names)/sizeof(slot->names[0]);
            const unsigned count=input->contacts>cap?cap:input->contacts;
            memcpy(slot->names,input->names,count*sizeof(slot->names[0]));
            slot->input.contacts=count;
            slot->input.names=(const char (*)[32])slot->names;
        } else {
            slot->input.names=NULL;
        }
        slot->snapshot=*committed;
        slot->deadline=deadline;
        slot->result=LUA_APP_INVALID;
        slot->timing=(script_frame_timing_t){0};
        slot->frame=(lua_app_frame_t){0};
        pool->serial+=SLOT_TAG_INCREMENT;
        *lease=pool->active=(script_lease_t){pool->serial,i};
        atomic_store(&pool->slots[i],lease->tag|SLOT_QUEUED);
        return true;
    }
    return false;
}

script_lease_result_t script_lease_receive_render(script_lease_pool_t *pool,script_lease_t lease,
    script_frame_scope_t live,uint64_t now,lua_app_frame_t *frame)
{
    if (!valid_lease(lease) || pool->active.tag!=lease.tag || pool->active.slot!=lease.slot)
        return SCRIPT_LEASE_REJECTED;
    atomic_uint *control=&pool->slots[lease.slot];
    script_lease_slot_t *slot=&pool->buffers[lease.slot];
    unsigned value=atomic_load(control);
    unsigned stage=value&SLOT_STATE_MASK;
    if (value!=(lease.tag|stage) || stage==SLOT_DRAINING) return SCRIPT_LEASE_BUSY;

    const bool expired=now>=script_frame_commit_deadline(slot->deadline);
    const bool current=same_scope(slot->scope,live);
    if (!expired && current && stage!=SLOT_READY) return SCRIPT_LEASE_PENDING;

    bool committed_once=false;
    if (stage==SLOT_READY && !expired && current && slot->result==LUA_APP_OK &&
        slot->timing.has_cpu && slot->timing.cpu_us<=SCRIPT_WORK_CPU_US) {
        *frame=slot->frame;
        committed_once=true;
    }
    unsigned next;
    do {
        stage=value&SLOT_STATE_MASK;
        next=SLOT_FREE;
        if (stage==SLOT_RUNNING) {
            const unsigned other=atomic_load(&pool->slots[lease.slot^1U])&SLOT_STATE_MASK;
            next=lease.tag|(other==SLOT_RETIRED?SLOT_DRAINING:SLOT_RETIRED);
        }
    } while (!atomic_compare_exchange_strong(control,&value,next));
    if ((next&SLOT_STATE_MASK)!=SLOT_DRAINING) pool->active=(script_lease_t){0};
    if (committed_once) return SCRIPT_LEASE_COMMITTED;
    return expired?SCRIPT_LEASE_EXPIRED_UNCOMMITTED:SCRIPT_LEASE_REJECTED;
}
