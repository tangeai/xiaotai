#ifndef XIAOTAI_UPLINK_PAUSE_DIAG_H
#define XIAOTAI_UPLINK_PAUSE_DIAG_H
/* Experiment only; reset before workers, one playback producer and one
 * capture consumer. Capture/DSP and receive/connection lifetime are untouched. */
#ifndef XIAOTAI_UPLINK_PAUSE_DIAG
#define XIAOTAI_UPLINK_PAUSE_DIAG 0
#endif
#if XIAOTAI_UPLINK_PAUSE_DIAG
#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#define XUP_PAUSE_AFTER_MS 10000U
#if XIAOTAI_UPLINK_PAUSE_DIAG == 2
#define XUP_RESUME_AFTER_MS 20000U
#else
#define XUP_RESUME_AFTER_MS 0U
#endif
typedef struct {
    atomic_uint first_ms;
    atomic_bool armed;
    bool paused;
    bool resumed;
    uint32_t skipped, last_report;
} xup_diag_t;
static inline void xup_diag_reset(xup_diag_t *s)
{
    atomic_store_explicit(&s->armed, false, memory_order_relaxed);
    atomic_store_explicit(&s->first_ms, 0U, memory_order_relaxed);
    s->paused=false;s->resumed=false;s->skipped=0;s->last_report=0;
}
static inline void xup_diag_first(xup_diag_t *s, uint32_t now)
{
    if (atomic_load_explicit(&s->armed, memory_order_relaxed)) return;
    atomic_store_explicit(&s->first_ms, now, memory_order_relaxed);
    atomic_store_explicit(&s->armed, true, memory_order_release);
}
static inline bool xup_diag_gate(xup_diag_t *s, uint32_t now, bool eligible)
{
    if (!atomic_load_explicit(&s->armed, memory_order_acquire)) return false;
    uint32_t first=atomic_load_explicit(&s->first_ms, memory_order_relaxed);
    /* Capture may sample now immediately BEFORE playback publishes first.
     * Treat that small future timestamp as not due, not a 2^32-ms elapsed.
     * Sessions must remain shorter than the unsigned half-range (~24 days). */
    uint32_t elapsed=now-first;
#if XUP_RESUME_AFTER_MS
    if (elapsed<UINT32_C(0x80000000) &&
        elapsed>=XUP_RESUME_AFTER_MS) {
        s->resumed=true;
        s->paused=false;
    }
#endif
    if (!s->resumed && elapsed<UINT32_C(0x80000000) && elapsed>=XUP_PAUSE_AFTER_MS)
        s->paused=true;
    if (s->paused && eligible) ++s->skipped;
    return s->paused;
}
#endif
#endif
