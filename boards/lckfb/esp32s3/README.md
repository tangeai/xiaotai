# 立创·实战派 ESP32-S3

> 板卡照片待补。本板使用 `ESP32-S3-WROOM-1-N16R8` 模组；请以
> SZPI ESP32-S3 AIROBOT 和 PCB（印刷电路板）V1.0.1 丝印核对实物。

完整的环境、构建、烧录和验证步骤见
[板卡使用说明](../../../docs/boards/lckfb-esp32s3/README.md)。本页只记录板级代码职责。

当前工程使用 **ESP-IDF v6.1.1**；先在仓库根目录执行
`. tools/activate_esp_idf.sh`，用 `idf.py --version` 核对后再构建。

## 构建与烧录

    python3 tools/build.py --board lckfb-esp32s3
    cd firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai
    idf.py -p <串口> flash monitor

首次操作和已知限制见[工程说明](../../../firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai/README.md)。

构建入口是 `firmware/esp-idf/esp32s3/lckfb-esp32s3-xiaotai`。工程使用共享的
ESP-IDF（乐鑫物联网开发框架）平台组件和独立板级适配层。

板级代码的职责如下：

- `board_config.h` 保存接线和 PCA9557 扩展器配置；
- `board_adapter.c` 管理 I²C（芯片间串行总线）、摄像头、功放和音频器件；
- `board_display.c` 管理屏幕、触摸和背光；
- `starter_media` 处理 AEC（声学回声消除）、音视频编码和会话媒体队列。

完整固件和实板产品流程已经跑通。发布前仍需按统一的 HIL（硬件在环测试）格式，
归档固件校验值、测试日期和日志摘要。

## 可选外围设备

默认变体使用声明的 ST7789（原生 240×320，旋转后 320×240，RGB565）和 FT6336。
本板 LCD SPI 为写入接线，屏幕拆除时请选 `no-display`，屏幕和摄像头都拆除时选
`audio-only`。仅拆除摄像头可选 `no-camera`。`light-display` 使用原屏，仅展示联网、
语音状态、音量、闭麦和连接错误，触摸输入不启用。触摸初始化失败或全画布分配失败时，
默认变体也可降级到轻量显示。

选项示例 `python3 tools/build.py --board lckfb-esp32s3 --variant audio-only`。
无屏与轻量模式使用原有语音和手机端入口。音频收发仍依赖 ES7210、ES8311
和板载功放。可选配置的实板启动与听说验证待完成。

无屏和轻量界面保留原有唤醒词、手机配网入口及开发控制台。BOOT 保留原生启动用途，
仅已有完整触摸界面继续沿用原来的 BOOT 快捷手势。音量和闭麦由已有产品意图及持久化设置控制。

如需无屏接听，参考变体 `audio-only-key` 使用 V1.0.1 的 5 针多功能扩展口。
将常开瞬时干接点接在 **GPIO10 和 GND** 之间，固件启用内部上拉；GPIO11、3.3 V 和
5 V 留空。按信号名称核对端子。来电响铃后短按接听，空闲时短按启动或结束 AI，
双击沿用拒接和快捷呼叫。上电按住及长按不触发业务动作。这个附件配置待实板验收。
[立创实战派官方扩展口说明](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/introduction.html)
