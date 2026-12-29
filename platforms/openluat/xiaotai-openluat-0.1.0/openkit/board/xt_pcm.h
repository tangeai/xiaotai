#ifndef XT_PCM_H
#define XT_PCM_H
#include <stdint.h>
typedef struct {
    uint32_t input,output,queued,submitted,underruns,busy,overflows;
} xt_pcm_stats_t;
int xt_pcm_push(const int16_t *pcm,unsigned n);
int xt_pcm_level(unsigned output,unsigned input);
void xt_pcm_state(xt_pcm_stats_t *stats);
int xt_pcm_drain_input(void);
void xt_pcm_flush(void);
uint32_t xt_pcm_seal(int enable);
int xt_pcm_read_pair(int16_t *pcm,int16_t *render,uint32_t *at);
int xt_pcm_gain(unsigned spk,unsigned pga,unsigned adc);
#endif
