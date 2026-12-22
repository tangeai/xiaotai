#pragma once
#include <stdbool.h>
#include <stdint.h>

/* One consumer, 20 ms frames. Local clocks only. A shortfall raises the
 * dequeue-age target in 20 ms steps; after quiet periods release it slowly.
 * Keep the 160 ms expiry and ingress overflow policy independent. */
typedef struct {
    uint32_t last_take, decay_at;
    int32_t age_q4;
    unsigned boost_ms;
    bool running, started, reopened, ramp, bridged, pending, stressed;
} xiaotai_live_clock_t;

static inline void xiaotai_live_pressure(xiaotai_live_clock_t *c, uint32_t now)
{
    if (c->stressed) return;
    c->stressed = true;
    if (c->boost_ms < 40U) c->boost_ms += 20U;
    c->decay_at = now + 45000U;
}

static inline bool xiaotai_live_ready(xiaotai_live_clock_t *c, uint32_t now,
    uint32_t tail, unsigned frames, unsigned age_ms, bool full)
{
    c->pending = false;
    if (c->boost_ms && (int32_t)(now - c->decay_at) >= 0) {
        c->boost_ms -= 20U;
        c->decay_at = now + 45000U;
    }
    int32_t left = (int32_t)(tail - now);
    uint32_t since = now - c->last_take;
    if (c->running && !frames && !c->bridged && since < 90U &&
        left <= 12 && left >= -8) {
        /* A single decaying 10 ms continuation, never a loop of old speech. */
        xiaotai_live_pressure(c, now);
        c->pending = true;
        c->bridged = true;
        return false;
    }
    if (c->running && (left <= -4 || since >= 100U)) {
        if (since < 100U) xiaotai_live_pressure(c, now);
        c->running = false;
    }
    if (!frames) return false;
    c->reopened = !c->running;
    c->ramp = c->reopened || c->bridged;
    if (!c->running) {
        unsigned goal = c->started ? 3U : 4U;
        if (!full && frames < goal && age_ms < 60U) return false;
        if (!c->started) c->age_q4 = 40 * 16;
        c->started = c->running = true;
    } else {
        int32_t error = (int32_t)age_ms * 16 - c->age_q4;
        c->age_q4 += (error + (error < 0 ? -8 : 8)) / 16;
    }
    c->last_take = now;
    c->stressed = c->bridged = false;
    return true;
}

/* Keep 210's correction limit. Vary the target without inserting silence
 * or stopping a healthy stream to fill up a larger buffer. */
static inline unsigned xiaotai_live_samples_16k(const xiaotai_live_clock_t *c)
{
    int error = (40 + (int)c->boost_ms) * 16 - c->age_q4;
    int delta = (error + (error < 0 ? -24 : 24)) / 48;
    if (delta > 8) delta = 8;
    if (delta < -8) delta = -8;
    return (unsigned)(320 + delta);
}
