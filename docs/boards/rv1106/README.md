# 幸狐 Luckfox Pico Ultra W

[返回开发板目录](../README.md) · [工程说明](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/README.md)

[中文](README.md) · [English](README.en.md)

板卡 ID 为 `rv1106`。参考配置为 Luckfox Pico Ultra W、720×720 电容触摸屏和 MIS5001 摄像头。

[首板探针记录](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json)按应用包区分实测范围，列出硬件接线和待核对规格。

![幸狐 Pico Ultra W，已接入屏幕和摄像头](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/assets/luckfox-pico-ultra-w.png)

## 烧录

新板用幸狐工具把匹配的 Buildroot `update.img` 烧入 eMMC。系统启动后，通过 USB ADB 安装编译生成的应用包。后续应用更新沿用 ADB 安装方式。 [首次烧录](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/flash.md) · [应用安装与更新](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md)

## 首次使用

在触屏首页点 Wi-Fi 图标完成配网，再使用设备验证码绑定小钛账号。功能入口和使用条件见[功能与操作](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md)。

## 规格

| 项目 | 参考配置 |
| --- | --- |
| 芯片和系统 | Rockchip RV1106、eMMC、Buildroot Linux |
| 显示和触摸 | 720×720 RGB 电容触摸屏 |
| 摄像头 | MIS5001 |
| 联网 | Ultra W Wi-Fi |

## 音视频参数

参考板使用板载麦克风和扬声器输出。摄像头、通话和实时查看的能力以[功能与操作](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md)为准。

## 环境与依赖

使用 Ubuntu 和匹配的幸狐 Buildroot SDK、TiRTC SDK。设置 `SDK_ROOT` 与 `TIRTC` 后构建。 [构建环境和依赖版本](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/build.md)

## 原理图与硬件资料

型号、接线和 eMMC 烧录工具见[幸狐 RV1106 官方文档](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/)。

## 开发

从[工程说明](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/README.md)了解目录分工，从[产品二次开发](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/development.md)开始修改与验证。

## 编译

在仓库根目录执行：

```bash
python3 tools/build.py --board rv1106
```

应用包生成在 `firmware/rk/rv1106/luckfox-pico-ultra-w/dist/`。 [构建和打包说明](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/build.md)

## 测试

装板后核对服务状态，逐项检查触屏、配网、绑定、AI 对话及本次改动涉及的音视频功能。 [安装验收步骤](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md)

## 排查

看不到 ADB 设备时，先确认开发板已正常启动。安装、升级和日志排查见[板端部署](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md)。

## 验证状态与已知限制

功能范围、依赖的平台配置和音视频限制见[功能与操作](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md)。实板结论以被测板型、系统镜像、应用包和记录范围为准。
