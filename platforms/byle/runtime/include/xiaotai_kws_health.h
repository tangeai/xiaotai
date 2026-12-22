#ifndef XIAOTAI_KWS_HEALTH_H
#define XIAOTAI_KWS_HEALTH_H
#include <stdint.h>

struct kws209_counts {
    uint32_t adc, gate, ans, feed, run, candidate, pass;
};
enum { KWS209_BIND = 1, KWS209_ADC, KWS209_FEED, KWS209_PROCESS, KWS209_LIVE };
struct kws209_health {
    struct kws209_counts base;
    uint32_t since;
    unsigned watching, fault, used;
};

/* One uninterrupted settling window after a new binding. Otherwise require
 * the same stalled stage twice. Silence and rejected words are not faults. */
static inline unsigned kws209_step(struct kws209_health *s, uint32_t now,
                                   int idle, int bound, struct kws209_counts c)
{
    if (!idle || !s->watching) {
        s->watching = idle;
        s->since = now;
        s->base = c;
        s->fault = 0;
        return 0;
    }
    if (bound) {
        if (now - s->since < 1200U) return 0;
        /* A live audio path needs no teardown, even without a wake hit. */
        if (c.feed != s->base.feed && c.run != s->base.run) {
            s->watching = 0;
            return KWS209_LIVE;
        }
        return KWS209_BIND;
    }
    if (s->used || now - s->since < 2000U) return 0;
    unsigned fault = 0;
    if (c.gate == s->base.gate) {
        if (c.adc == s->base.adc) fault = KWS209_ADC;
        else if (c.feed == s->base.feed) fault = KWS209_FEED;
        else if (c.run == s->base.run) fault = KWS209_PROCESS;
    }
    s->base = c;
    s->since = now;
    unsigned repeat = fault == s->fault ? fault : 0;
    s->fault = fault;
    return repeat;
}

static inline void kws209_attempted(struct kws209_health *s, unsigned reason)
{
    s->watching = 0;
    if (reason != KWS209_BIND) s->used = 1; /* one stall repair per boot */
}
#endif
