#ifndef XIAOTAI_COMPAT_MODULES_AEC_H
#define XIAOTAI_COMPAT_MODULES_AEC_H

/* Beken AEC API surface used by xiaotai_audio.c.
 *
 * Byle provides a different AEC library (aec_init/aec_fill_in_data/
 * aec_fill_ref_data/aec_output_read). The current bridge is a pass-through
 * that preserves the API and reference accounting; replacing aec_proc() with
 * the Byle algorithm is the remaining audio-quality task. */

#include <stdint.h>

typedef struct AECContext AECContext;

enum {
    AEC_CTRL_CMD_GET_FRAME_SAMPLE = 1,
    AEC_CTRL_CMD_GET_TX_BUF,
    AEC_CTRL_CMD_GET_RX_BUF,
    AEC_CTRL_CMD_GET_OUT_BUF,
    AEC_CTRL_CMD_SET_FLAGS,
    AEC_CTRL_CMD_SET_MIC_DELAY,
    AEC_CTRL_CMD_SET_EC_DEPTH,
    AEC_CTRL_CMD_SET_TxRxThr,
    AEC_CTRL_CMD_SET_TxRxFlr,
    AEC_CTRL_CMD_SET_REF_SCALE,
    AEC_CTRL_CMD_SET_VOL,
    AEC_CTRL_CMD_SET_NS_LEVEL,
    AEC_CTRL_CMD_SET_NS_PARA,
    AEC_CTRL_CMD_SET_DRC,
};

uint32_t aec_size(uint32_t max_delay_points);
void aec_init(AECContext *context, int sample_rate_hz);
int aec_ctrl(AECContext *context, uint32_t command, uint32_t argument);
int aec_proc(AECContext *context, int16_t *reference, int16_t *microphone,
             int16_t *output);

/* The Byle SDK already exports aec_init/aec_fill_in_data/... from cpu.a.
 * Route the Beken-shaped calls to the XiaoTai bridge names. */
#define aec_size xt_aec_size
#define aec_init xt_aec_init
#define aec_ctrl xt_aec_ctrl
#define aec_proc xt_aec_proc

#endif
