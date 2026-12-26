// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct AECContext AECContext;

enum AEC_CTRL_CMD {
    AEC_CTRL_CMD_NULL = 0,
    AEC_CTRL_CMD_GET_MIC_DELAY,
    AEC_CTRL_CMD_SET_MIC_DELAY,
    AEC_CTRL_CMD_GET_EC_DEPTH,
    AEC_CTRL_CMD_SET_EC_DEPTH,
    AEC_CTRL_CMD_GET_NS_LEVEL,
    AEC_CTRL_CMD_SET_NS_LEVEL,
    AEC_CTRL_CMD_GET_DRC,
    AEC_CTRL_CMD_SET_DRC,
    AEC_CTRL_CMD_GET_FLAGS,
    AEC_CTRL_CMD_SET_FLAGS,
    AEC_CTRL_CMD_SET_VOL,
    AEC_CTRL_CMD_SET_REF_SCALE,
    AEC_CTRL_CMD_SET_TxRxThr,
    AEC_CTRL_CMD_SET_TxRxFlr,
    AEC_CTRL_CMD_SET_ECRSD1,
    AEC_CTRL_CMD_SET_ECRSD2,
    AEC_CTRL_CMD_SET_RSDBAND,
    AEC_CTRL_CMD_SET_NS_PARA,
    AEC_CTRL_CMD_SET_PARAMS,
    AEC_CTRL_CMD_SET_EC_COE,
    AEC_CTRL_CMD_SET_DRC_TAB,
    AEC_CTRL_CMD_GET_RX_BUF,
    AEC_CTRL_CMD_GET_TX_BUF,
    AEC_CTRL_CMD_GET_OUT_BUF,
    AEC_CTRL_CMD_GET_FRAME_SAMPLE,
};

uint32_t aec_size(uint32_t delay_max);
void aec_init(AECContext *aec, int16_t sample_rate);
void aec_ctrl(AECContext *aec, uint32_t cmd, uint32_t arg);
void aec_proc(AECContext *aec, int16_t *ref, int16_t *mic, int16_t *out);
