# 乐鑫 ESP-Mosaico（ESP32-S31，480×480 方屏）· 3.0 板卡清单

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/espressif-esp-mosaico-v3/README.md)。按 `espressif-esp-mosaico-v3` 选包，重启后核对 `3.0.0`（build 1000）。默认不开热点配网，请先在 Vibe Mode 保存可用的 2.4 GHz Wi-Fi。

[中文详页](../../../docs/boards/espressif-esp-mosaico-v3/README.md) · [English guide](../../../docs/boards/espressif-esp-mosaico-v3/README.en.md) · 固件版本与验证范围以详页为准。

3.0 的 schema 2 板卡清单只写硬件事实。使用 [companion 产品清单](../../../products/companion/product.json)、[ESP-IDF 共享工程](../../../firmware/esp-idf/app) 和 [S31 芯片配置](../../../firmware/esp-idf/common/chips/esp32s31)。构建与分区核对见[板卡指南](../../../docs/boards/espressif-esp-mosaico-v3/README.md)。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S31，16 MB flash，16 MB 八线 PSRAM；只支持 ESP-IDF 6.1 |
| 屏 | 480×480 AMOLED，CO5300，QSPI；清单里 `kind` 用 `color-lcd` 表示彩色像素屏 |
| 触摸 | CST9217（V1.0）或 CST9220（V1.2），I2C |
| 音频 | ES8311，16 kHz；采集双声道：麦克风 + 回采（回声消除用） |
| 按键 | Function 键作主按键；POWER、BOOT 不给应用用 |
| 网络 | Wi-Fi |
| 级别 | T2：彩屏 + 音频，没有摄像头 |

**禁止整片擦除或从 `0x0` 写入。** 保留出厂系统和 `0x200000` 的共享 NVS（非易失存储）。只写应用时用详页所列的 `_app.bin`，核对板上分区表后仅写 `main_app`（`0x210000`）。源码构建用 `tools/firmware/app_only_flash.py` 检查计划，复位用 `--after watchdog-reset`。

未签名的 `.irisfw` 仅供兼容的 Vibe Mode 恢复系统（≥ 0.2.0）安装，会同时更新 `0x8000` 分区表扇区。仅允许改应用时不要选它。

板表由 [board.json](board.json) 生成，电源时序由 [board_hooks.c](board_hooks.c) 执行。使用以下可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| 屏 + 触摸 | `xiaotai/drivers/display_co5300.h`（QSPI，SPI2，40 MHz；厂家的初始化序列；亮度寄存器当背光；区域偶数起止） | D0..D3 = GPIO36/51/35/9，CS 50；时钟/复位 V1.0 = 44/42，V1.2 = 42/44；触摸 0x5a、400 kHz，复位与中断不用 |
| 音频 | `xiaotai/drivers/audio_es8311.h`（I2S0，16 kHz，MCLK×256；采集第二声道是回采） | ES8311 在 0x19；MCLK 54、BCLK 37、WS 49、DIN 40、DOUT 52；功放 GPIO45，开后等 120 ms；麦克风增益 30 dB |
| 按键 | `xiaotai/drivers/button_gpio.h` | Function 键 GPIO7，低有效，上拉，去抖 30 ms |
| 电源 | `xiaotai/drivers/power_gpio.h` | VCC_3V3（GPIO60，低有效）50 ms PWM 软启动；V1.0 的编解码器供电 GPIO56（高有效） |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；板子自带系统（Vibe Mode）存在 `sysmeta` 分区的网络作后备，只读 |

V1.0 和 V1.2 使用同一份固件。供电前在 I2C0（GPIO0/1）依次探测 IMU（0x69）和电量计（0x55），每个地址最多一次。任一应答即停止，按 V1.0 复用 I2C0 并拉高 GPIO56。仅两个地址都明确无应答才按 V1.2 打开 I2C1（SDA 56、SCL 3），此时 GPIO56 不能再驱动供电。超时或总线异常会中止初始化。诊断列出实际打开的总线：仅 I2C0 对应 V1.0，I2C0 和 I2C1 对应 V1.2。

本机没有网络配置且未禁止导入时，可从启动器只读回退。两个键名按网络名、密码顺序声明；清单不保存凭据。
