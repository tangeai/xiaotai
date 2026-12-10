#pragma once

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"

/*
 * 自组板:ESP32-S3 N16R8 + INMP441 数字麦克风 + MAX98357A 功放 + SSD1306 OLED。
 * 本板无摄像头、无触摸屏;为满足小钛 S3 产品层的显示屏要求,
 * 在空闲 GPIO 上初始化一块虚拟 ST7789 屏(不接实物,渲染进内存)。
 */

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

/* I2C 总线(接 OLED 0x3C;小钛本板暂不驱动 OLED,总线留给扩展) */
#define BOARD_I2C_PORT I2C_NUM_0
#define BOARD_I2C_SDA GPIO_NUM_41
#define BOARD_I2C_SCL GPIO_NUM_42
#define BOARD_I2C_HZ 100000U

/* 虚拟屏(ST7789 驱动初始化,引脚悬空不接实物,渲染结果不可见) */
#define LCD_HOST SPI3_HOST
#define LCD_H_RES 320
#define LCD_V_RES 240
#define LCD_NATIVE_H_RES 240
#define LCD_NATIVE_V_RES 320
#define LCD_SWAP_XY true
#define LCD_MIRROR_X true
#define LCD_MIRROR_Y false
#define LCD_PIN_SCLK GPIO_NUM_12
#define LCD_PIN_MOSI GPIO_NUM_11
#define LCD_PIN_DC GPIO_NUM_10
#define LCD_PIN_BL GPIO_NUM_9
#define LCD_BACKLIGHT_ON_LEVEL 0
#define LCD_BACKLIGHT_OFF_LEVEL 1
#define LCD_PIXEL_CLOCK_HZ (80U * 1000U * 1000U) /* 与 lckfb 参考板一致,刷新耗时减半 */
#define LCD_RGB_ELEMENT_ORDER_RGB 0
#define LCD_DRAW_LINES 10
#define TOUCH_I2C_HZ 400000U

/* 音频参数(小钛 AEC 契约:16kHz 采集 [麦克风,参考] 交织对) */
#define AUDIO_HW_SAMPLE_RATE_HZ 16000U
/* 平台 starter_media.c 的板级契约宏(缺失则编译失败):
 * - AUDIO_TDM_SLOTS:平台断言强制 4。本板不用 TDM(双 I2S 标准模式),
 *   该宏在平台层只做断言不参与配置,定义为 4 满足契约即可。
 * - AUDIO_I2S_DMA_DESC_NUM × FRAME_NUM:平台用它估算"write_pcm 返回后
 *   仍在途音频"的保守上界(仅诊断统计)。本板 = 播放环最大占位
 *   (前导 1280+1 块 320≈1920) + spk DMA 320 = 2240 样本 = 140ms。 */
#define AUDIO_TDM_SLOTS 4U
#define AUDIO_I2S_DMA_DESC_NUM 7U
#define AUDIO_I2S_DMA_FRAME_NUM 320U
/* 内部采集乘数 ×mult/8:初值 16 即 ×2(实测电平健康)。
 * 上游 set_capture_gain 传来 ES7210 模拟 dB 档(18/24/30/33/36),
 * board_adapter.c 里换算成 8/11/14/16/19,默认 33dB→16 保持 ×2。 */
#define AUDIO_MIC_DEFAULT_GAIN 64U
/* 恒定前导抖动缓冲:播放队列攒够 80ms 才开播,保证播放延迟恒定 */
#define AUDIO_SPK_LEAD_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 1000U * 80U)
#define AUDIO_SPK_RING_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 2U) /* 播放缓冲 500ms */
/* AEC 软件参考延迟:DMA 20ms + 功放 ~4ms */
#define AUDIO_REF_DELAY_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 1000U * 24U)
#define AUDIO_REF_RING_SAMPLES (AUDIO_HW_SAMPLE_RATE_HZ / 4U) /* 参考延迟线 250ms */
