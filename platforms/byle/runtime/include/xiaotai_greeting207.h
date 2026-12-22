#ifndef XIAOTAI_GREETING207_H
#define XIAOTAI_GREETING207_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* Capture worker owns the latch. Queue, end and tail are sampled together
 * under the playback mutex. The tail advances on accepted PCM only. */
typedef struct {
    unsigned reason, silent, rejected, invalid, live;
    uint32_t release_tail;
} greeting207_t;

static inline bool greeting207_enabled(bool opus_rx, bool alaw16_tx, unsigned mode)
{
    return opus_rx && alaw16_tx && mode == 1;
}

static inline bool greeting207_hold(greeting207_t *g, bool played, bool ended,
                                    bool busy, uint32_t now, uint32_t tail)
{
    if (g->reason) return false;
    if (!played || busy) return true;
    /* Recheck on every read. A late packet extends the tail. The long
     * fallback avoids permanent mute if the UI drops round_end. */
    if ((int32_t)(now - tail) < (ended ? 160 : 3000)) return true;
    g->release_tail = tail;
    g->reason = ended ? 1 : 2;
    return false;
}

static inline void greeting207_silence(uint8_t *alaw, size_t samples)
{
    memset(alaw, 0xd5, samples); /* G.711 A-law positive zero */
}
#endif
