/* Beken AEC API bridge on Byle.
 *
 * v1 is a pass-through with the Beken working-buffer contract so the rest of
 * the audio pipeline (reference ring, diagnostics, 20 ms framing) is exercised.
 * Replacing aec_proc() with the pi32v2 AEC library is tracked as the audio
 * quality task; the interface does not change. */
#include <modules/aec.h>

#include "byle_compat.h"

#include <string.h>

#define AEC_MAX_FRAME 960U
#define AEC_MAX_DELAY 1024U

struct AECContext {
    int sample_rate;
    uint32_t frame_samples;
    uint32_t frame_bytes;
    uint32_t mic_delay;
    int16_t mic[AEC_MAX_FRAME];
    int16_t ref[AEC_MAX_FRAME];
    int16_t out[AEC_MAX_FRAME];
};

uint32_t xt_aec_size(uint32_t max_delay_points)
{
    (void)max_delay_points;
    return (uint32_t)sizeof(struct AECContext);
}

void xt_aec_init(AECContext *context, int sample_rate_hz)
{
    if (context == NULL) return;
    memset(context, 0, sizeof(*context));
    context->sample_rate = sample_rate_hz;
    context->frame_samples = (uint32_t)sample_rate_hz / 50U;
    if (context->frame_samples > AEC_MAX_FRAME) {
        context->frame_samples = AEC_MAX_FRAME;
    }
    context->frame_bytes = context->frame_samples * (uint32_t)sizeof(int16_t);
}

int xt_aec_ctrl(AECContext *context, uint32_t command, uint32_t argument)
{
    if (context == NULL) return -1;
    void *pointer = (void *)(uintptr_t)argument;
    switch (command) {
    case AEC_CTRL_CMD_GET_FRAME_SAMPLE:
        if (pointer == NULL) return -1;
        *(uint32_t *)pointer = context->frame_samples;
        return 0;
    case AEC_CTRL_CMD_GET_TX_BUF:
        if (pointer == NULL) return -1;
        *(uint32_t *)pointer = (uint32_t)(uintptr_t)context->mic;
        return 0;
    case AEC_CTRL_CMD_GET_RX_BUF:
        if (pointer == NULL) return -1;
        *(uint32_t *)pointer = (uint32_t)(uintptr_t)context->ref;
        return 0;
    case AEC_CTRL_CMD_GET_OUT_BUF:
        if (pointer == NULL) return -1;
        *(uint32_t *)pointer = (uint32_t)(uintptr_t)context->out;
        return 0;
    case AEC_CTRL_CMD_SET_MIC_DELAY:
        context->mic_delay = argument;
        return 0;
    default:
        return 0;
    }
}

int xt_aec_proc(AECContext *context, int16_t *reference, int16_t *microphone,
             int16_t *output)
{
    (void)reference;
    if (context == NULL || microphone == NULL || output == NULL) return -1;
    memcpy(output, microphone, context->frame_bytes);
    return 0;
}
