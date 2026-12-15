# 幸狐 Luckfox Pico Ultra W

完整的环境、构建、烧录和验证步骤见 [板卡使用说明](../../../docs/boards/rv1106/README.md)。

- 板卡 ID 为 `rv1106`，构建入口为 `python3 tools/build.py --board rv1106`。
- 参考硬件使用 eMMC、LF40-720720-ARK 电容触摸屏和 MIS5001 摄像头。
- [首板探针记录](probe-report.hardware.json)列出实板设备树、屏幕转接、音频路径及各应用包的验证范围。PCB 和转接板版次、扬声器功率与阻抗待实物核对。
- 板级 SDK 版本、参考配置和系统镜像依据见 [系统基线](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/third_party/firmware-baseline.json)。
