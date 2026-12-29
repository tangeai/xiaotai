#pragma once
#include <stdint.h>
/* One exclusive WeChat or LIVE capture lease. All levels are absolute 16-bit PCM
 * units, accumulated once per 20 ms block. No samples leave this adapter. */
typedef struct {
    uint32_t blocks, speech, far, limited, boosted, before, after;
    uint32_t in_peak, out_peak, clipped;
    uint32_t mix,mix_in,mix_out,solo,solo_in,solo_out,protected_blocks,matched;
} wx_voice_stats_t;
void wx_voice_reset(void);
void wx_voice_realign(void);
void wx_voice_before_aec(const int16_t *pcm);
void wx_voice_process(int16_t *pcm,const int16_t *render,unsigned level);
void wx_voice_stats(wx_voice_stats_t *out);
