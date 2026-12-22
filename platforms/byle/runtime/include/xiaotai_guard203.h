#ifndef XIAOTAI_GUARD203_H
#define XIAOTAI_GUARD203_H
#include <stdint.h>

/* RX is already holding an A1. Allow up to two 1272 B pool blocks
 * (plus allocator/page rounding) and a 24 KiB playback stack switch.
 * This is a preflight, not a cross-core reservation. */
static inline int rx203_admit(unsigned physical, unsigned bytes)
{
    return bytes && bytes <= 1599U && physical >= (24U+3U)*1024U;
}

/* Only readiness is retryable. Never replay a wake into another session. */
static inline int wake203_action(int blocked, unsigned owner_epoch, unsigned now_epoch,
                                 int ready, int busy, uint32_t now, uint32_t deadline)
{
    if (blocked || owner_epoch!=now_epoch || (int32_t)(now-deadline)>=0) return -1;
    return ready && !busy;
}
static inline int kws203_idle(int owned, int incoming, int switching, int rtc_busy)
{
    return !(owned || incoming || switching || rtc_busy);
}

/* Mode 2 remains explicitly half duplex. Mode 1 with live ansA may
 * open after the initial 20 reference blocks. Local prompts veto outside. */
static inline int greeting203_hold(unsigned mode, int aec, int held, unsigned elapsed)
{
    return held && (mode!=1 || !aec || elapsed<320U);
}
#endif
