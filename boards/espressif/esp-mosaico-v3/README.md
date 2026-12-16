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

板表：`board.c`（纯 C，`xiaotai/board_ops.h`）。现在只有身份和诊断，零件驱动逐个接入；接入前 `xiaotai_hal_require()` 如实报缺。核心板 V1.0 和 V1.2 的差异（I2C 引脚、屏时钟与复位脚互换、编解码器供电）由板级适配在开机时识别，不分 variant。
