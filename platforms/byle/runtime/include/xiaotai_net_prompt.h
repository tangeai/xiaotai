#ifndef XIAOTAI_NET_PROMPT_H
#define XIAOTAI_NET_PROMPT_H
#include <stdint.h>

enum { NET204_NONE, NET204_SETUP, NET204_DOWN, NET204_BUSY, NET204_UP, NET204_FAIL };
enum { NET204_BOOT, NET204_CONFIG, NET204_OFFLINE, NET204_IP, NET204_READY };

/* Single writer: control task. Durations are unsigned across tick wrap. */
typedef struct {
    uint32_t since, delay, queued, sent;
    unsigned char phase, automatic, pending, last;
} net204_state;

static inline void net204_queue(net204_state *s, unsigned kind, uint32_t now)
{
    if (s->last == kind && now - s->sent < 12000U) return;
    s->pending = kind;
    s->queued = now;
}

static inline void net204_sent(net204_state *s, uint32_t now)
{
    s->last = s->pending;
    s->sent = now;
    s->pending = NET204_NONE;
}

static inline unsigned net204_step(net204_state *s, uint32_t now, int setup,
                                    int ip, int rtc, int expired_wake)
{
    unsigned phase = setup ? NET204_CONFIG : ip ? NET204_IP : NET204_OFFLINE;
#ifdef XIAOTAI_204D2
    /* Distinguish a healthy service from an IP-only connection. */
    if (phase == NET204_IP && rtc) phase = NET204_READY;
#endif
    if (phase != s->phase) {
        s->delay = setup ? 2000U : s->phase == NET204_BOOT ? 12000U : 3000U;
        s->since = now;
#ifdef XIAOTAI_204D2
        if (phase == NET204_IP) s->delay = 15000U;
        s->automatic = phase <= NET204_IP;
#else
        s->automatic = phase != NET204_IP;
#endif
        s->phase = phase;
        s->pending = NET204_NONE;
    }
    if (s->last && now - s->sent >= 12000U) s->last = NET204_NONE;
    if (s->pending == NET204_BUSY && rtc) s->pending = NET204_NONE;
    if (expired_wake || (s->automatic && now - s->since >= s->delay)) {
        s->automatic = 0;
        if (setup || !ip || !rtc)
            net204_queue(s, setup ? NET204_SETUP : !ip ? NET204_DOWN : NET204_BUSY, now);
    }
    /* A delayed success may wait for a verification stream. Never replay
     * an old failure after a call, a reconnect or a later wake. */
    if (s->pending && now - s->queued >= (s->pending == NET204_UP ? 15000U : 5000U))
        s->pending = NET204_NONE;
    return s->pending;
}

#ifdef XIAOTAI_204D1
void xiaotai_net_tone_event(int connected);
void xiaotai_net_setup_failed(void);
int xiaotai_audio_net_prompt(unsigned kind);
int xiaotai_board_net_prompt(unsigned kind);
void xiaotai_board_net_stop(void);
void xiaotai_board_net_watch(uint32_t now);
void xiaotai_audio_net_watch(void);
int xiaotai_board_tone_active(void);
#endif
#endif
