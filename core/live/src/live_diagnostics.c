// SPDX-License-Identifier: MIT
/* Diagnostics storage for core/desk live business: retains #144 original media
 * failure alongside independent cleanup/shutdown errors without masking, plus
 * generation arbitration counters. */
#include "live_state.h"

#include "xiaotai/port/log.h"
#include <string.h>

void live_diag_ai_interrupt(uint64_t rtc, const char *source, int64_t trigger, xiaotai_media_status_t status)
{
    const int64_t done = xiaotai_time_us();
    XIAOTAI_LOGI("live_session", "ai interrupt rtc_gen=%llu source=%s t_interrupt=%lld t_done=%lld elapsed_us=%lld media=%d",
                 (unsigned long long)rtc, source, (long long)trigger, (long long)done,
                 (long long)(done - trigger), (int)status);
}

static xiaotai_live_diagnostics_t s_diag;

void live_diag_reset(void)
{
    live_lock_ensure();
    live_lock_acquire();
    memset(&s_diag, 0, sizeof s_diag);
    live_lock_release();
}

void live_diag_record_media_failure(uint64_t generation, xiaotai_media_status_t original,
                                    xiaotai_media_status_t cleanup_media, xiaotai_err_t cleanup_cloud,
                                    xiaotai_err_t cleanup_pump)
{
    live_lock_ensure();
    live_lock_acquire();
    s_diag.last_media_failed_generation = generation;
    s_diag.original_media_status = original;
    s_diag.cleanup_media_status = cleanup_media;
    s_diag.cleanup_cloud_err = cleanup_cloud;
    s_diag.cleanup_pump_err = cleanup_pump;
    ++s_diag.media_failures;
    if (cleanup_media != XIAOTAI_MEDIA_OK) ++s_diag.cleanup_errors;
    if (cleanup_cloud != XIAOTAI_OK) ++s_diag.cleanup_errors;
    if (cleanup_pump != XIAOTAI_OK) ++s_diag.cleanup_errors;
    live_lock_release();
}

void live_diag_count_stale(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.stale_events_discarded;
    live_lock_release();
}

void live_diag_count_dup_ring(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.duplicate_rings_ignored;
    live_lock_release();
}

void live_diag_count_handover_req(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.handovers_requested;
    live_lock_release();
}

void live_diag_count_handover_done(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.handovers_completed;
    live_lock_release();
}

void live_diag_count_pump_start(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.pump_starts;
    live_lock_release();
}

void live_diag_count_pump_stop(void)
{
    live_lock_ensure();
    live_lock_acquire();
    ++s_diag.pump_stops;
    live_lock_release();
}

void live_diag_snapshot(xiaotai_live_diagnostics_t *out)
{
    if (!out) return;
    live_lock_ensure();
    live_lock_acquire();
    *out = s_diag;
    live_lock_release();
}

void xiaotai_live_get_diagnostics(xiaotai_live_diagnostics_t *out)
{
    live_diag_snapshot(out);
}
