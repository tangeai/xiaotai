#pragma once

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"

#define BOARD_HAS_COLOR_LCD 0
#define BOARD_HAS_CAMERA 0
#define BOARD_HAS_TOUCH 0
#define BOARD_AUDIO_STANDARD_I2S 1

/* AI 对话按键:BOOT 键 */
#define BOARD_AI_BUTTON_GPIO GPIO_NUM_0

/* 用户已占用的 GPIO:0(按键) 4,5,6(麦克风) 7,15,16(功放) 41,42(OLED) 19,20(USB 控制台) */

/* 麦克风 INMP441:I2S0 RX,32bit 立体声(数据在左声道) */
#define MIC_I2S_PORT I2S_NUM_0
#define MIC_BCLK GPIO_NUM_5
#define MIC_WS GPIO_NUM_4
#define MIC_DIN GPIO_NUM_6
#define MIC_I2S_DMA_DESC_NUM 6U
#define MIC_I2S_DMA_FRAME_NUM 240U

/* 功放 MAX98357A:I2S1 TX,16bit 立体声(单声道复制到双声道) */
#define SPK_I2S_PORT I2S_NUM_1
#define SPK_BCLK GPIO_NUM_15
#define SPK_WS GPIO_NUM_16
#define SPK_DOUT GPIO_NUM_7
#define SPK_I2S_DMA_DESC_NUM 2U
#define SPK_I2S_DMA_FRAME_NUM 160U /* 2×160 帧 = 20ms DMA 深度 */

/* SSD1306 文字屏，I2C0。 */
#define BOARD_I2C_PORT I2C_NUM_0
#define BOARD_I2C_SDA GPIO_NUM_41
#define BOARD_I2C_SCL GPIO_NUM_42

/* 音频参数(小钛 AEC 契约:16kHz 采集 [麦克风,参考] 交织对) */
#define AUDIO_HW_SAMPLE_RATE_HZ 16000U
/* 公共播放计时用的在途上界，包含播放环和 20 ms TX DMA。 */
#define AUDIO_I2S_DMA_DESC_NUM 7U
#define AUDIO_I2S_DMA_FRAME_NUM 320U
/* INMP441 数字增益采用八分之一单位，原 PR 默认 ×8。 */
#define AUDIO_MIC_DEFAULT_GAIN 64U
/* 播放启动前导为 80 ms，短音频等待前导时间后同样排空。 */
#define AUDIO_SPK_LEAD_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 1000U * 80U)
#define AUDIO_SPK_RING_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 2U) /* 播放缓冲 500ms */
/* AEC 软件参考延迟:DMA 20ms + 功放 ~4ms */
#define AUDIO_REF_DELAY_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 1000U * 24U)
#define AUDIO_REF_RING_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 4U) /* 参考延迟线 250ms */
