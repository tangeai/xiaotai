#ifndef XIAOTAI_NET204D2_H
#define XIAOTAI_NET204D2_H
#include <stdint.h>

enum { JOIN_WAIT, JOIN_READY, JOIN_SAVED, JOIN_SETUP };

/* Never issue SET_WIFICFG over an association already owned by the module.
 * A cached IPv4 address alone cannot prove that this link is up. */
static inline int join204(uint32_t elapsed, int associated, int fresh_ip,
                          int saved, unsigned requests, uint32_t last, int manual)
{
    if (manual) return JOIN_SETUP;
    if (associated && fresh_ip) return JOIN_READY;
    if (elapsed < 10000U) return JOIN_WAIT;
    if (associated) return elapsed >= 30000U ? JOIN_SETUP : JOIN_WAIT;
    if (!saved) return JOIN_SETUP;
    if (requests && elapsed - last < 10000U) return JOIN_WAIT;
    return requests < 2 ? JOIN_SAVED : JOIN_SETUP;
}
#endif
