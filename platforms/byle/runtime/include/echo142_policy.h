#ifndef ECHO142_POLICY_H
#define ECHO142_POLICY_H
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
/* First cloud round is the greeting in the current server contract.
 * Local prompts are separately included. No text/VAD inference. */
typedef struct { bool first, seen, ended; } echo142_round_t;
static inline void echo142_reset(echo142_round_t *p) {
    *p=(echo142_round_t){.first=true};
}
static inline void echo142_offer(echo142_round_t *p) {p->seen=true;}
static inline void echo142_boundary(echo142_round_t *p,bool ended) {
    p->ended=ended;
}
/* Caller owns serialization. Tail comes from accepted PCM, never round_end.
 * A missing end is fail-closed for the greeting, visible in hold counters. */
static inline bool echo142_hold(echo142_round_t *p,unsigned mode,
    bool local_prompt,bool busy,uint32_t now,uint32_t tail) {
    bool drained=!busy && (int32_t)(now-tail)>=20;
    if (p->first && p->seen && p->ended && drained) p->first=false;
    return local_prompt || ((mode==2 || p->first) && p->seen &&
        (!p->ended || !drained));
}
typedef struct { uint64_t energy; uint32_t samples,near,peak; } pcm142_t;
static inline void pcm142_add(pcm142_t *p,const int16_t *pcm,size_t n) {
    for(size_t i=0;i<n;i++) {
        int32_t v=pcm[i];uint32_t a=v<0?(uint32_t)-v:(uint32_t)v;
        if(a>p->peak)p->peak=a;
        if(a>=32000)p->near++;
        p->energy+=(uint64_t)((int64_t)v*v);p->samples++;
    }
}
static inline uint32_t pcm142_rms(const pcm142_t *p) {
    uint32_t x=p->samples?(uint32_t)(p->energy/p->samples):0;
    uint32_t r=0,b=1u<<30;
    while(b>x)b>>=2;
    while(b){if(x>=r+b){x-=r+b;r=(r>>1)+b;}else r>>=1;b>>=2;}
    return r;
}
#endif
