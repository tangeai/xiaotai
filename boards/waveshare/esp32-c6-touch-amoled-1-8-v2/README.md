# 微雪 ESP32-C6-Touch-AMOLED-1.8 V2

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md)。按 `waveshare-esp32-c6-touch-amoled-1-8-v2` 选包，重启后核对 `3.0.0`（build 1000）。

[中文详页](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) · [English guide](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.en.md) · 固件版本与验证范围以详页为准。

板级接线清单，配 3.0 共享工程 `firmware/esp-idf/app`。使用、编译和验证状态见[板卡使用说明](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md)，硬件事实和证据等级见 [Hardware IR](../../../docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/hardware-ir.json)。

**只适用硬件 V2。** V2 用 CO5300 屏和 CST820 触摸。V1 引脚相同，但屏和触摸控制器不同。V3（PCB 丝印 V1.2）改过部分引脚，接入时用自己的板 ID。构建时不检查实物版次，须人工核对。

- **启动脚**：GPIO4、5、8、9 分别接屏幕数据线 D3、屏幕片选、I2C 数据线和 BOOT 键，登记在 `boards/schema/chips.json`。触摸中断接 GPIO15，本清单用轮询，不占这个脚。
- **扩展口**：TCA9554（`0x20`）的 P4、P5 是屏幕和触摸复位，低有效；P7 是功放使能，高有效。时序在 `board_hooks.c`：先关功放，再依次复位触摸和屏幕。
- **屏幕**：可见区从控制器第 16 列开始。没有独立背光，只能开关，不能调光。
- **按键**：BOOT 兼任主键。PWR 键接电源芯片，状态另经扩展口 P3 可读；现有按键接线只支持直连 GPIO，所以记为软件不可读。
