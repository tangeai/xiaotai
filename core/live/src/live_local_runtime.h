// SPDX-License-Identifier: MIT
#pragma once
#include "live_session_internal.h"

/* Wake-only builds share the passive lease without enabling the desk UI. */
#if LIVE_LOCAL_WORKERS
#include "local.h"

bool live_local_drain_ai_owner(uint64_t rtc);
#else
static inline bool live_local_drain_ai_owner(uint64_t rtc) { (void)rtc; return false; }
static inline void live_sess_inputs_worker(const live_ai_io_op_t *op) { (void)op; }
static inline void live_local_sound_pause(void) {}
static inline bool live_local_sound_idle(void) { return true; }
#endif

#if LIVE_WATCH_WORKER
#include "live_watch.h"

static inline uint64_t live_passive_rtc_gen_locked(uint64_t gen)
{
    /* Reserve earlier IDs for sensor restarts until the passive listener
     * promotes. Its RTC generation must be newer than every attempted path. */
    g_live_variant.local_media_next = live_alloc_rtc_gen_locked(gen);
    return live_alloc_rtc_gen_locked(g_live_variant.local_media_next + UINT32_MAX);
}

#else
static inline void live_watch_worker(void) {}

static inline uint64_t live_passive_rtc_gen_locked(uint64_t gen)
{
    return live_alloc_rtc_gen_locked(gen);
}

static inline bool live_watch_owned_locked(void) { return false; }
uint32_t live_watch_passive_mask_owner(void);
static inline bool live_watch_defer_locked(uint64_t passive, bool incoming)
{
    (void)passive;
    (void)incoming;
    return false;
}
static inline void live_watch_lease_owner(const xiaotai_lease_event_t *event) { (void)event; }
static inline void live_watch_relinquish_owner(void) {}
static inline void live_watch_quiesced(void) {}
static inline void live_local_tick(void) {}
#endif
