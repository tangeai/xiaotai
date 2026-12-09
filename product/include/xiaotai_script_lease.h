#ifndef XIAOTAI_SCRIPT_LEASE_H
#define XIAOTAI_SCRIPT_LEASE_H

#include <stdatomic.h>
#include "xiaotai_script_engine.h"

enum { SCRIPT_LEASE_SLOTS=2 };
typedef struct { uint32_t tag; unsigned slot; } script_lease_t;
typedef enum {
    SCRIPT_LEASE_BUSY, SCRIPT_LEASE_PENDING, SCRIPT_LEASE_COMMITTED,
    SCRIPT_LEASE_REJECTED, SCRIPT_LEASE_EXPIRED_UNCOMMITTED
} script_lease_result_t;

/* Keep the two independent slot buffers in PSRAM on ESP. Each worker owns
 * the engine and output of its slot. The UI owns both inputs before queueing. */
typedef struct {
    script_engine_t engine;
    script_frame_scope_t scope;
    lua_app_input_t input;
    char names[8][32];
    int32_t words[LUA_APP_SAVE_WORDS];
    uint64_t deadline;
    lua_app_checkpoint_t snapshot, proposal;
    lua_app_frame_t frame;
    script_frame_timing_t timing;
    lua_app_result_t result;
} script_lease_slot_t;

/* Keep synchronization words in internal memory. A slot's FREE transition
 * is the last action of the old owner and releases its large buffers. */
typedef struct {
    atomic_uint slots[SCRIPT_LEASE_SLOTS];
    script_lease_slot_t *buffers;
    script_lease_t active;
    uint32_t serial;
} script_lease_pool_t;

void script_lease_init(script_lease_pool_t *pool,script_lease_slot_t slots[SCRIPT_LEASE_SLOTS]);

/* The UI persists the checkpoint and effect ledger independently of the
 * lanes. It can dispatch or acknowledge each committed ticket only once. */
bool script_lease_submit(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_frame_scope_t scope,const lua_app_input_t *input,uint64_t now,
    const lua_app_checkpoint_t *committed,const int32_t words[LUA_APP_SAVE_WORDS],
    script_lease_t *lease);
bool script_lease_submit_preferred(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_frame_scope_t scope,const lua_app_input_t *input,uint64_t now,
    const lua_app_checkpoint_t *committed,const int32_t words[LUA_APP_SAVE_WORDS],
    unsigned preferred_slot,script_lease_t *lease);
/* The effects buffer is written only on COMMITTED. The caller must explicitly
 * disposition a rejected or expired input before submitting another intent. */
script_lease_result_t script_lease_receive(script_lease_pool_t *pool,script_checkpoint_pending_t *pending,
    script_lease_t lease,script_frame_scope_t live,const lua_app_input_t *authority,uint64_t now,
    lua_app_checkpoint_t *committed,lua_app_frame_t *effects);

script_lease_slot_t *script_lease_claim(script_lease_pool_t *pool,script_lease_t lease);
bool script_lease_worker_revoked(const script_lease_pool_t *pool,script_lease_t lease);
void script_lease_worker_finish(script_lease_pool_t *pool,script_lease_t lease);

bool script_lease_has_free_slot(const script_lease_pool_t *pool);
bool script_lease_is_active(const script_lease_pool_t *pool);
bool script_lease_retire_active(script_lease_pool_t *pool,script_checkpoint_pending_t *pending);
bool script_lease_submit_render(script_lease_pool_t *pool,script_frame_scope_t scope,
    const lua_app_input_t *input,uint64_t deadline,const lua_app_checkpoint_t *committed,
    script_lease_t *lease);
script_lease_result_t script_lease_receive_render(script_lease_pool_t *pool,script_lease_t lease,
    script_frame_scope_t live,uint64_t now,lua_app_frame_t *frame);

#endif
