/* Included by xiaotai_log.c so the native SDK file list stays unchanged. */
#include "xiaotai_diag_log.h"
#include <string.h>

#define DIAG_EVENT_SLOTS 4U
typedef struct {
    uint32_t epoch, at_ms, heap_free, heap_min, physical_free;
    int result;
    unsigned kind, wechat;
    uint32_t call_tag;
    xiaotai_diag_offer_t offer;
} diag_event_t;
static diag_event_t s_diag_events[DIAG_EVENT_SLOTS];
static atomic_uint s_diag_event_states[DIAG_EVENT_SLOTS]
    __attribute__((used, section(".sram_spinlock_section")));
static xiaotai_netdiag_snapshot_t s_net_snapshot;
static unsigned s_net_seq, s_net_part;
static unsigned s_event_cursor, s_event_part;
static atomic_uint s_event_overflow
    __attribute__((used, section(".sram_spinlock_section")));

/* Called exactly once by logger initialization, before publishing any worker.
 * Never lazily reset a live outbox from a producer or a later app_start(). */
static void diag_log_init(void)
{
    for (unsigned i = 0; i < DIAG_EVENT_SLOTS; ++i)
        atomic_init(&s_diag_event_states[i], 0U);
    atomic_init(&s_event_overflow, 0U);
    memset(s_diag_events, 0, sizeof(s_diag_events));
    memset(&s_net_snapshot, 0, sizeof(s_net_snapshot));
    s_net_seq = s_net_part = s_event_cursor = s_event_part = 0U;
}

void xiaotai_diag_event_overflow(void)
{
    atomic_fetch_add_explicit(&s_event_overflow, 1U, memory_order_relaxed);
}

uint32_t xiaotai_diag_call_tag(const char *call_id)
{
    if (!call_id || !*call_id) return 0U;
    uint32_t tag = 2166136261U;
    while (*call_id) tag = (tag ^ (uint8_t)*call_id++) * 16777619U;
    return tag;
}

static bool diag_event_latch(const diag_event_t *event)
{
    for (unsigned i = 0; i < DIAG_EVENT_SLOTS; ++i) {
        unsigned empty = 0;
        if (atomic_compare_exchange_strong_explicit(&s_diag_event_states[i],
                &empty, 1, memory_order_acquire, memory_order_relaxed)) {
            s_diag_events[i] = *event;
            atomic_store_explicit(&s_diag_event_states[i], 2, memory_order_release);
            return true;
        }
    }
    return false;
}

bool xiaotai_diag_memory_latch(uint32_t epoch, uint32_t at_ms,
                              uint32_t heap_free, uint32_t heap_min,
                              uint32_t physical_free)
{
    diag_event_t event = { .kind = 1, .epoch = epoch, .at_ms = at_ms,
        .heap_free = heap_free, .heap_min = heap_min,
        .physical_free = physical_free };
    return diag_event_latch(&event);
}

bool xiaotai_diag_outbound_latch(uint32_t epoch, uint32_t at_ms,
                                int result, unsigned wechat, uint32_t call_tag)
{
    diag_event_t event = { .kind = 2, .epoch = epoch, .at_ms = at_ms,
        .result = result, .wechat = !!wechat, .call_tag = call_tag };
    return diag_event_latch(&event);
}

bool xiaotai_diag_offer_latch(const xiaotai_diag_offer_t *offer)
{
    if (!offer) return false;
    diag_event_t event = { .kind = 3, .offer = *offer };
    return diag_event_latch(&event);
}

bool xiaotai_diag_net_pending(void) { return s_net_part != 0; }

bool xiaotai_diag_net_submit(const xiaotai_netdiag_snapshot_t *snapshot)
{
    if (s_net_part || !snapshot) return false;
    s_net_snapshot = *snapshot;
    ++s_net_seq;
    s_net_part = 1;
    return true;
}

static bool diag_event_poll(void)
{
    for (unsigned inspected = 0; inspected < DIAG_EVENT_SLOTS; ++inspected) {
        unsigned i = s_event_cursor;
        unsigned ready = 2;
        if (!s_event_part && !atomic_compare_exchange_strong_explicit(
                &s_diag_event_states[i], &ready, 3,
                memory_order_acquire, memory_order_relaxed)) {
            s_event_cursor = (i + 1U) % DIAG_EVENT_SLOTS;
            continue;
        }
        diag_event_t *e = &s_diag_events[i];
        int accepted;
        if (e->kind == 2) {
            accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_app",
                "wechat voip outbound result=%d wechat=%u generation=%u call_tag=%08x at_ms=%u\n",
                e->result, e->wechat, e->epoch, (unsigned)e->call_tag, e->at_ms);
        } else if (e->kind == 3) {
            const xiaotai_diag_offer_t *o = &e->offer;
            accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_app",
                "wechat voip offer outbound=%u stale=%u mismatch=%u generation=%u pending_gen=%u call_tag=%08x at_ms=%u\n",
                !!o->outbound, !!o->stale, !!o->mismatch, o->generation,
                o->pending_generation, (unsigned)o->call_tag, o->at_ms);
        } else if (!s_event_part) {
            accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "byle_osal",
                "memory stage=ai_downlink_first part=1/2 epoch=%u at_ms=%u heap_free_bytes=%u heap_min_bytes=%u\n",
                e->epoch, e->at_ms, e->heap_free, e->heap_min);
        } else {
            accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "byle_osal",
                "memory stage=ai_downlink_first part=2/2 epoch=%u at_ms=%u physical_free_bytes=%u physical_free_pages=%u page_bytes=128\n",
                e->epoch, e->at_ms, e->physical_free, e->physical_free / 128U);
        }
        if (accepted) {
            if (e->kind == 1 && !s_event_part) {
                s_event_part = 1;
            } else {
                s_event_part = 0;
                atomic_store_explicit(&s_diag_event_states[i], 0, memory_order_release);
                s_event_cursor = (i + 1U) % DIAG_EVENT_SLOTS;
            }
        } else if (!s_event_part) {
            /* Restore READY after a failed first-part attempt. A partial event
             * remains owned by this consumer until its second part is accepted. */
            atomic_store_explicit(&s_diag_event_states[i], 2, memory_order_release);
        }
        return true;
    }
    return false;
}

void xiaotai_diag_log_poll(void)
{
    if (diag_event_poll() || !s_net_part) return;
    const xiaotai_netdiag_snapshot_t *s = &s_net_snapshot;
    int accepted = 0;
#define U64(value) ((unsigned long long)(value))
    switch (s_net_part) {
    case 1:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=1/6 at_ms=%u epoch=%u active=%u trp_valid=%u trp_rc=%d codec=%s rx_unit=packets q_unit=%s drop_unit=%s\n",
            s_net_seq, s->at_ms, s->epoch, !!s->active, s->trp_rc == 0, s->trp_rc,
            s->opus ? "opus16k" : "alaw8k", s->opus ? "packets" : "bytes",
            s->opus ? "packets" : "bytes");
        break;
    case 2:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=2/6 down_rx=%u down_wr=%u down_drop=%u down_q=%u down_peak=%u\n",
            s_net_seq, s->down_rx, s->down_wr, s->down_drop, s->down_q, s->down_peak);
        break;
    case 3:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=3/6 up_tx=%llu up_bytes=%llu nack=%llu retx=%llu\n",
            s_net_seq, U64(s->up_tx), U64(s->up_bytes), U64(s->nack), U64(s->retx));
        break;
    case 4:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=4/6 sq_depth=%llu sq_drop=%llu sp_cur=%u sp_peak=%u sp_drop=%llu unacked=%llu\n",
            s_net_seq, U64(s->sq_depth), U64(s->sq_drop), s->sp_cur, s->sp_peak,
            U64(s->sp_drop), U64(s->unacked));
        break;
    case 5:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=5/6 gap_nack=%llu repaired=%llu jbuf_depth=%llu jbuf_drop=%llu\n",
            s_net_seq, U64(s->gap_nack), U64(s->repaired), U64(s->jbuf_depth), U64(s->jbuf_drop));
        break;
    case 6:
        accepted = xiaotai_log_try_write(XIAOTAI_LOG_INFO, "xiaotai_audio",
            "[netdiag] seq=%u part=6/6 pacer_kbps=-1 seq_gap=-1 reorder=-1 rssi=-1 tx_retry=-1 tx_fail=-1 bwe=-1 logdrop=%u event_overflow=%u\n",
            s_net_seq, xiaotai_log_dropped(),
            atomic_load_explicit(&s_event_overflow, memory_order_relaxed));
        break;
    }
#undef U64
    if (accepted && ++s_net_part == 7) s_net_part = 0;
}
