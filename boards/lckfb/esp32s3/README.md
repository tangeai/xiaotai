# 立创·实战派 ESP32-S3

[中文详页](../../../docs/boards/lckfb-esp32s3/README.md) · [English guide](../../../docs/boards/lckfb-esp32s3/README.en.md) · 固件版本与验证范围以详页为准。

[实物图](../../../docs/images/boards/lckfb-esp32s3.webp)只供选型。核对 `ESP32-S3-WROOM-1-N16R8` 模组、SZPI ESP32-S3 AIROBOT 与 PCB（印刷电路板）V1.0.1 丝印，照片中的版次仍需核实。

本页只适用 [2.x 独立工程 `lckfb-esp32s3`](../../../docs/boards/lckfb-esp32s3/README.md)。同一块板使用 3.0 时，请转到 [共享工程 `lckfb-szpi-esp32s3`](../../../docs/boards/lckfb-szpi-esp32s3/README.md)，不要混用工程或镜像。

当前工程使用 **ESP-IDF v6.1.1**；先在仓库根目录执行
`. tools/activate_esp_idf.sh`，再进入下列工程目录核对工具版本。

## 构建与烧录

    python3 tools/build.py --board lckfb-esp32s3
    cd firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai
    idf.py --version
    idf.py -p <串口> flash monitor

首次操作和已知限制见[工程说明](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/README.md)。

构建入口是 `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai`。工程使用共享的
ESP-IDF（乐鑫物联网开发框架）平台组件和独立板级适配层。

板级代码的职责如下：

- `board_config.h` 保存接线和 PCA9557 扩展器配置；
- `board_adapter.c` 管理 I²C（芯片间串行总线）、摄像头、功放和音频器件；
- `board_display.c` 管理屏幕、触摸和背光；
- `starter_media` 处理 AEC（声学回声消除）、音视频编码和会话媒体队列。

2.x 的实板范围见[历史记录](../../../docs/boards/lckfb-esp32s3/README.md#验证状态与已知限制)，仅适用于所列构建。

## 原配与可选外围设备

`default` 对应 V1.0.1 原配硬件。ST7789 使用固定驱动，原生 240×320，逻辑 320×240 RGB565；
这条 SPI 接线不读面板 ID。触控 FT6336 初始化失败时，屏幕可退到轻量状态界面。
没有可用显示时，语音与配网继续。原配完整界面沿用 BOOT 的运行时快捷手势，并保留上电下载行为；
无屏模式保留 BOOT 下载用途。

ES7210 麦克风、ES8311 和板载功放必需。AEC 使用 MIC1 与扬声器电气回采。
GC0308/GC2145 仅在获准的视频会话按原配总线启动，验证 320×240 RGB565 首帧后才发送
最多 8 fps 的 MJPEG。初始化或验帧失败时撤回视频支持，语音继续。
