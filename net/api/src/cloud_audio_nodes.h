// SPDX-License-Identifier: MIT
#pragma once
/* RTC owner only. Access selection is published with PENDING. Both room
 * and assistant use stream 1, so the stream number cannot identify either.
 * Keep timestamps across synchronous callbacks, format after poll/send. */
#include "xiaotai/framework.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include <stdio.h>

typedef struct {
    int64_t next_report_us;
    uint32_t up, down;
    bool assistant, dirty, tx_seen, rx_seen, round_started, listening;
    uint8_t rx_count, tx_tail;
    int64_t tx_at;
    /* One poll can deliver the previous reply, a cut and a new reply. */
    int64_t rx_at[2];
} CloudAudioNodes;

/* A local cut, its echo and a trailing round_end open one listening
 * window. Do not log an extra upload if audio has already resumed. */
static inline void audio_node_listen(CloudAudioNodes *n)
{
    if (!n->listening) n->tx_seen = false;
    n->listening = true;
    n->round_started = true;
}

static inline void audio_node_rx(CloudAudioNodes *n, bool joined)
{
    if (joined) {
        ++n->down;
        n->dirty = true;
    } else if (!n->assistant) return;
    if (!n->rx_seen && n->rx_count < sizeof n->rx_at / sizeof n->rx_at[0]) {
        n->rx_at[n->rx_count++] = xiaotai_time_us();
        n->rx_seen = true;
    }
}

static inline void audio_node_tx_ok(CloudAudioNodes *n, bool joined)
{
    if (joined) {
        ++n->up;
        n->dirty = true;
    } else if (!n->assistant) return;
    if (!n->tx_seen) {
        n->tx_at = xiaotai_time_us();
        n->tx_seen = true;
    }
}

static inline void audio_nodes_report(CloudAudioNodes *n, uint64_t generation)
{
    const unsigned long long gen = (unsigned long long)generation;
    if (n->tx_at) {
        XIAOTAI_LOGI("rtc", "%s rtc_gen=%llu t_first_audio_tx_ok=%lld", n->assistant ? "ai" : "room",
                     gen, (long long)n->tx_at);
        n->tx_at = 0;
    }
    for (unsigned i = 0; i < n->rx_count; ++i) {
        XIAOTAI_LOGI("rtc", "%s rtc_gen=%llu %s=%lld", n->assistant ? "ai" : "room", gen,
                     n->assistant ? "t_first_tts_rx" : "t_peer_first_audio_rx", (long long)n->rx_at[i]);
    }
    n->rx_count = 0;
    if (!n->dirty) return;
    const int64_t now = xiaotai_time_us();
    if (now < n->next_report_us) return;
    /* No payload allocation or per-frame queue traffic. Retry even if
     * audio stops immediately after a full queue rejected the last update. */
    n->next_report_us = now + 100000;
    xiaotai_args_t args = {0};
    snprintf(args.text, sizeof args.text, "%llu %u %u", gen, (unsigned)n->up, (unsigned)n->down);
    if (!xiaotai_event_emit("cloud.service.room_audio", &args, NULL, 0)) n->dirty = false;
}
