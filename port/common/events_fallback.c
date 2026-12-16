// SPDX-License-Identifier: MIT
/* Event bits of xiaotai/port/os.h for a system without a native event group,
 * built only from the port's own critical section, clock and delay. A port
 * compiles this file instead of its native events and defines
 * XIAOTAI_PORT_EVENTS_FALLBACK for its os implementation.
 *
 * Waits poll once per millisecond (each xiaotai_delay_ms(1) lasts at least one
 * tick), so a waiter wakes up to one tick late and costs a wake-up per tick;
 * use it to bring a new system up, then replace it with the native group. */
#include "xiaotai/port/os.h"

#include <string.h>

typedef struct {
    xiaotai_critical_t lock;
    uint32_t bits;
} fallback_events_t;

_Static_assert(sizeof(fallback_events_t) <= sizeof(xiaotai_events_t),
               "fallback events do not fit xiaotai_events_t");
_Static_assert(_Alignof(fallback_events_t) <= _Alignof(xiaotai_events_t),
               "fallback events need more alignment than xiaotai_events_t");

#define EVENTS(object) ((fallback_events_t *)(void *)(object))
#define USABLE_BITS 0x00ffffffU

xiaotai_err_t xiaotai_events_init(xiaotai_events_t *events)
{
    if (!events) return XIAOTAI_ERR_INVALID_ARG;
    memset(events, 0, sizeof(*events));
    xiaotai_critical_init(&EVENTS(events)->lock);
    return XIAOTAI_OK;
}

void xiaotai_events_set(xiaotai_events_t *events, uint32_t bits)
{
    fallback_events_t *self = EVENTS(events);
    xiaotai_critical_enter(&self->lock);
    self->bits |= bits & USABLE_BITS;
    xiaotai_critical_exit(&self->lock);
}

void xiaotai_events_clear(xiaotai_events_t *events, uint32_t bits)
{
    fallback_events_t *self = EVENTS(events);
    xiaotai_critical_enter(&self->lock);
    self->bits &= ~bits;
    xiaotai_critical_exit(&self->lock);
}

uint32_t xiaotai_events_get(xiaotai_events_t *events)
{
    fallback_events_t *self = EVENTS(events);
    xiaotai_critical_enter(&self->lock);
    const uint32_t bits = self->bits;
    xiaotai_critical_exit(&self->lock);
    return bits;
}

/* One look at the bits; clears the awaited ones when met and asked to. */
static bool check(fallback_events_t *self, uint32_t bits, bool all, bool clear, uint32_t *seen)
{
    xiaotai_critical_enter(&self->lock);
    *seen = self->bits;
    const bool met = all ? (*seen & bits) == bits : (*seen & bits) != 0;
    if (met && clear) self->bits &= ~bits;
    xiaotai_critical_exit(&self->lock);
    return met;
}

uint32_t xiaotai_events_wait(xiaotai_events_t *events, uint32_t bits, bool all, bool clear,
                             uint32_t timeout_ms)
{
    fallback_events_t *self = EVENTS(events);
    const int64_t until = xiaotai_time_us() + (int64_t)timeout_ms * 1000;
    uint32_t seen = 0;
    while (!check(self, bits, all, clear, &seen)) {
        if (timeout_ms != XIAOTAI_WAIT_FOREVER && xiaotai_time_us() >= until) break;
        xiaotai_delay_ms(1);
    }
    return seen;
}

void xiaotai_events_deinit(xiaotai_events_t *events) { (void)events; }
