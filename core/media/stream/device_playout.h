// SPDX-License-Identifier: MIT
#pragma once
#include "jitter.h"
#include "plc.h"
#include <string.h>

/* The playback worker owns every borrow. Keep one extra slot for a
 * fragmented frame. The transport's 40 ms packet bound is independent
 * of the 20 ms presentation clock. */
typedef struct {
    Jitter jitter;
    Plc plc;
    uint8_t data[XT_JITTER_SLOTS + 1][XIAOTAI_MEDIA_NET_FRAME];
    bool used[XT_JITTER_SLOTS + 1];
    unsigned partial, filled;
    uint32_t start, arrival;
} DevicePlayout;

static inline void playout_reset(DevicePlayout *p)
{
    xt_jitter_init(&p->jitter, true);
    xt_plc_init(&p->plc, XIAOTAI_MEDIA_NET_FRAME);
    memset(p->used, 0, sizeof p->used);
    p->filled = 0;
}

static inline void playout_commit(DevicePlayout *p)
{
    uint8_t *data = p->data[p->partial];
    memset(data + p->filled, 0xd5, XIAOTAI_MEDIA_NET_FRAME - p->filled);
    JitterFrame frame = {.data = data, .size = XIAOTAI_MEDIA_NET_FRAME, .media_ms = p->start};
    p->used[p->partial] = xt_jitter_push(&p->jitter, frame, p->arrival);
    p->filled = 0;
}

/* Reserve space for a discontinuous short tail plus two full slices. */
static inline bool playout_can_feed(const DevicePlayout *p)
{
    return p->jitter.count <= XT_JITTER_SLOTS - 3;
}

static inline void playout_feed(DevicePlayout *p, JitterFrame packet, uint32_t arrival)
{
    /* A source restart is not a multi-second loss. Compare modulo the
     * sender clock so natural wrap and bounded reordering remain intact. */
    uint32_t reference = p->filled ? p->start + p->filled / 8 : p->jitter.last_id;
    uint32_t delta = packet.media_ms - reference;
    if ((p->filled || p->jitter.started) && delta > 1000 && 0u - delta > 1000) playout_reset(p);
    if (p->filled && packet.media_ms != reference) playout_commit(p);
    JitterFrame slice;
    while (xt_alaw_slice(&packet, &slice)) {
        unsigned at = 0;
        while (at < slice.size) {
            if (!p->filled) {
                unsigned i = 0;
                while (i <= XT_JITTER_SLOTS && p->used[i]) ++i;
                if (i > XT_JITTER_SLOTS) return;
                p->partial = i;
                p->start = slice.media_ms + at / 8;
                p->arrival = arrival;
            }
            unsigned take = XIAOTAI_MEDIA_NET_FRAME - p->filled;
            if (take > slice.size - at) take = slice.size - at;
            memcpy(p->data[p->partial] + p->filled, slice.data + at, take);
            at += take;
            p->filled += take;
            if (p->filled == XIAOTAI_MEDIA_NET_FRAME) playout_commit(p);
        }
    }
}

static inline JitterResult playout_render(DevicePlayout *p, uint32_t now, bool continuous,
                                          xiaotai_media_bridge_t *bridge, int16_t *pcm)
{
    Jitter *q = &p->jitter;
    if (p->filled && now - p->arrival >= 40) playout_commit(p);
    if (!q->count && !continuous && q->empty_losses >= 5) return XT_JITTER_WAIT;
    JitterFrame frame;
    JitterResult result = xt_jitter_pop(q, now, &frame);
    if (result == XT_JITTER_WAIT) return XT_JITTER_WAIT;
    const uint8_t *data = result == XT_JITTER_MISSING ? NULL : frame.data;
    int16_t narrow[XIAOTAI_MEDIA_NET_FRAME];
    xt_plc_frame(&p->plc, NULL, data, narrow);
    if (data) {
        for (unsigned i = 0; i <= XT_JITTER_SLOTS; ++i)
            if (data == p->data[i]) p->used[i] = false;
    }
    if (!bridge->down_primed) {
        xiaotai_media_up2_reset(&bridge->up, narrow[0]);
        bridge->down_primed = true;
    }
    xiaotai_media_up2_process(&bridge->up, narrow, XIAOTAI_MEDIA_NET_FRAME, pcm, XIAOTAI_MEDIA_BOARD_FRAME);
    if (result == XT_JITTER_PLAY) ++bridge->stats.frames_down;
    return result;
}
