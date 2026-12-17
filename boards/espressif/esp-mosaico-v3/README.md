# 乐鑫 ESP-Mosaico（ESP32-S31，480×480 方屏）· 3.0 板卡清单

3.0 的 schema 2 板卡清单：只写硬件事实。产品选择（应用、交互、布局）在 [`products/mosaico-s31-basic`](../../../products/mosaico-s31-basic/product.json)。工程目录：[`firmware/esp-idf/esp32s31/mosaico-s31-xiaotai`](../../../firmware/esp-idf/esp32s31/mosaico-s31-xiaotai/README.md)。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S31，16 MB flash，16 MB 八线 PSRAM；只支持 ESP-IDF 6.1 |
| 屏 | 480×480 AMOLED，CO5300，QSPI；清单里 `kind` 用 `color-lcd` 表示彩色像素屏 |
| 触摸 | CST9217（V1.0）或 CST9220（V1.2），I2C |
| 音频 | ES8311，16 kHz；采集双声道：麦克风 + 回采（回声消除用） |
| 按键 | Function 键作主按键；POWER、BOOT 不给应用用 |
| 网络 | Wi-Fi |
| 级别 | T2：彩屏 + 音频，没有摄像头 |

分区：出厂系统占前 2 MB，小钛只装进 `main_app`（`ota_0`）；烧录只写应用槽（`tools/firmware/app_only_flash.py` 给出命令），用 `--after watchdog-reset`。

板表：`board.c`（纯 C，`xiaotai/board_ops.h`），零件全部来自 `hal/drivers` 的可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| 屏 + 触摸 | `xiaotai/drivers/display_co5300.h`（QSPI，SPI2，40 MHz；厂家的初始化序列；亮度寄存器当背光；区域偶数起止） | D0..D3 = GPIO36/51/35/9，CS 50；时钟/复位 V1.0 = 44/42，V1.2 = 42/44；触摸 0x5a、400 kHz，复位与中断不用 |
| 音频 | `xiaotai/drivers/audio_es8311.h`（I2S0，16 kHz，MCLK×256；采集第二声道是回采） | ES8311 在 0x19；MCLK 54、BCLK 37、WS 49、DIN 40、DOUT 52；功放 GPIO45，开后等 120 ms；麦克风增益 30 dB |
| 按键 | `xiaotai/drivers/button_gpio.h` | Function 键 GPIO7，低有效，上拉，去抖 30 ms |
| 电源 | `xiaotai/drivers/power_gpio.h` | VCC_3V3（GPIO60，低有效）50 ms PWM 软启动；V1.0 的编解码器供电 GPIO56（高有效） |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；板子自带系统（Vibe Mode）存在 `sysmeta` 分区的网络作后备，只读 |

核心板 V1.0 和 V1.2 的差异（I2C 引脚、屏时钟与复位脚互换、编解码器供电）由板表在开机时识别，不分 variant：V1.0 的 IMU（0x69）和电量计（0x55）在 GPIO0/GPIO1 上不上电也应答，探到就按 V1.0 走（全板一条 I2C0），否则 V1.2（板载芯片在 I2C1：SDA 56、SCL 3）。诊断（`AT+HAL`、开机 `xiaotai_hal_report()`）打印识别出的核心板版本、两条总线上应答的地址和各零件的计数。
