#ifndef AIR_AI_RESIDUAL_H
#define AIR_AI_RESIDUAL_H
#include <stdint.h>
/* State is owned exclusively by the serialized capture worker. Only
 * non-identifying aggregates survive individual 20 ms blocks. */
typedef struct {
    uint32_t far, suppressed, near, opens, tail, frames;
    uint32_t before, after, uplink, reference, max_level;
    uint32_t matched;
} ai_residual_stats_t;
void ai_residual_begin(void);
void ai_residual_reset_path(void);
void ai_residual_input(const int16_t *raw);
void ai_residual_process(int16_t *clean, const int16_t *render, unsigned mic_level);
const ai_residual_stats_t *ai_residual_stats(void);
#endif
