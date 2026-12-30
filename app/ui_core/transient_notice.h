// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Owner-local state shared by scene and strip renderers. Zero-initialize on mount. */
typedef struct {
    uint32_t started_ms;
    uint8_t seq, reason;
    bool seeded;
} ui_transient_notice_t;

static inline void ui_notice_dismiss(ui_transient_notice_t *notice)
{
    notice->reason = 0;
}

/* Return true only on a new presentation. Always consume the sequence, even
 * on mount, clear or preemption, so returning to idle never replays it. */
static inline bool ui_notice_update(ui_transient_notice_t *notice, uint8_t seq, uint8_t reason,
                                    uint32_t now, uint32_t duration_ms)
{
    const bool fresh = notice->seeded && seq && seq != notice->seq;
    notice->seeded = true;
    notice->seq = seq;
    if (fresh && reason) {
        notice->started_ms = now;
        notice->reason = reason;
        return true;
    }
    if (!seq || !reason || now - notice->started_ms >= duration_ms) ui_notice_dismiss(notice);
    return false;
}
