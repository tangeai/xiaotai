// SPDX-License-Identifier: MIT
#pragma once

// Bind display_panel_t and the local enter/leave/light/finish hooks before inclusion.
static inline int display_frame_ready(display_panel_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->frame_ready) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = light(t, true);
    if (!e) d->frame_ready = true;
    return finish(t, e, true, false);
}
