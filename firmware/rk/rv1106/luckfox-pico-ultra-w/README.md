# 探鸽小钛 RV1106 · Luckfox Pico Ultra W

[首次烧录](docs/flash.md) · [编译应用](docs/build.md) · [安装与更新](docs/deploy.md) · [功能与操作](docs/features.md) · [二次开发](docs/development.md)

探鸽小钛让开发板支持 **AI 聊天、微信通话、设备对讲和远程实时音视频**。这个版本运行在瑞芯微 RV1106 上，通过 Wi-Fi 联网。点击表情就能和 AI 对话，可用微信给设备打视频电话，也可以与同房间的其他设备按住讲话。

[![小钛系列功能示意：AI 聊天、微信通话、设备对讲和远程实时音视频](docs/assets/xiaotai.gif)](docs/features.md)

## 开发板与配件

| 产品实拍 | 板型和参考配置 | 烧录与更新 |
| --- | --- | --- |
| <a href="docs/assets/luckfox-pico-ultra-w.png"><img src="docs/assets/luckfox-pico-ultra-w.png" width="240" alt="幸狐 Pico Ultra W 实物，已连接 MIS5001 摄像头、触摸屏、外接喇叭和 Wi-Fi 天线"></a> | **幸狐 Luckfox Pico Ultra W**<br>瑞芯微 RV1106 · eMMC · Buildroot Linux<br>LF40-720720-ARK 4 寸 720×720 电容触摸屏<br>MIS5001 摄像头、Wi-Fi 模组、板载麦克风及外接喇叭 | [准备官方 SDK、编译源码](docs/build.md)<br>[新板烧录 Linux](docs/flash.md)<br>[已有系统，安装或更新应用](docs/deploy.md) |

照片中的设备启用了可选的“你好小钛”唤醒模型。公开版默认通过点击表情启动对话。模型授权与构建步骤见[语音唤醒](assets/kws/README.md)。

## 首次使用

1. **安装应用。** 新板先用幸狐工具把匹配的 Ultra W 系统镜像 `update.img` 烧入 eMMC。系统正常启动后，用 USB ADB 安装本项目编译的应用包。已有匹配系统的设备从安装应用开始。[首次烧录](docs/flash.md) · [安装步骤](docs/deploy.md)
2. **配网和绑定。** 在触屏首页点右上角 Wi-Fi 图标连接网络，再进入“⋯ → 设备设置 → 设备绑定”。用自己的小钛账号输入屏幕显示的绑定码。[绑定设备](https://xiaotai.chat/bind)
3. **体验音视频。** 点击表情发起 AI 对话，屏幕显示双方字幕，喇叭播放回复。随后在网页中打开设备的实时查看，确认摄像头画面和双向声音。[小钛设备列表](https://xiaotai.chat/devices)
4. **体验通话与监测。** 首页绿色电话会直接呼叫平台顺序中的首位微信联系人。要选择联系人或通话类型，进入“⋯ → 通讯录”。多人对讲也在“⋯”里。点首页的声波 AI 图标进入声音监测，首次使用需手动开启。[功能全览与使用条件](docs/features.md)
5. **体验视频监测。** 从“⋯ → 视频监测”开启本地明火筛查。跌倒筛查需要额外安装适配的人体模型。需要微信告警时，请在同一页面手动选择已授权联系人并开启自动呼叫。[视频监测与告警限制](docs/features.md#本地视频监测与微信告警)

## 开始开发

| 我想做什么 | 从这里开始 |
|---|---|
| 看设备能做什么，哪些功能需要平台配置 | [功能与使用条件](docs/features.md) |
| 拿一块新板，从 Windows 安装 Linux | [首次全量烧录与上电](docs/flash.md) |
| 在 Ubuntu 准备官方 SDK 并编译自己的版本 | [从源码构建](docs/build.md) |
| 把应用装到板上，查看版本、运行状态和日志 | [安装与更新应用](docs/deploy.md) |
| 启用本地跌倒筛查 | [准备 RKNN 依赖并安装人体模型](docs/build.md#本地视频监测) |
| 改界面、接入新的设备业务或更换硬件 | [产品二次开发](docs/development.md) |
| 确认哪些代码与资源可以随产品分发 | [许可和第三方组件](THIRD_PARTY_NOTICES.md) |

准备好幸狐 SDK 构建产物和 TiRTC C SDK 后，从仓库根目录运行 `python3 tools/build.py --board rv1106`。构建入口按板卡清单调用本工程，准备依赖并生成 `dist/<版本>.tar`。应用包通过 USB ADB 安装，幸狐 SDK 和 TiRTC C SDK 通过构建变量引用。

## 系统与 SDK

应用链接官方 TiRTC RV1103 standard 2.3.0 包。幸狐提供适用于 Ultra W 的 Linux 基础系统，也可以按板型自行编译。微信与多人房间使用的协商地址须由所选 TiRTC 库支持，旧版 HTTP 端点需要供应方适配库和单独配置。[功能与已知限制](docs/features.md) · [依赖版本](docs/build.md)

## 代码目录

| 路径 | 开发内容 |
|---|---|
| `src/app_main.c`、`src/services/` | 应用入口、设置、联网、声音监测、业务状态 |
| `src/ui/`、`src/platform/` | LVGL 页面、RGA 视频处理 |
| [`product/`](../../../../product/) | 微信联系人选择、AI 正常结束策略及小程序码资源 |
| [`platforms/rk/`](../../../../platforms/rk/) | Linux framebuffer、触摸及背光适配 |
| `src/rv1106_media.c` | 摄像头、硬件视频编码、麦克风、喇叭和音频处理 |
| `vendor/device-core/src/` | 基于 TiRTC 的绑定、AI 会话、微信、设备互呼、房间和实时查看 |
| `include/`、`config/` | 应用接口与运行配置 |
| `tools/`、`scripts/` | 检查 SDK、构建依赖、打包和板端安装 |
| `assets/`、`third_party/` | 字体清单、第三方来源和许可 |

自有应用代码采用 [MIT 许可证](LICENSE)。TiRTC 和瑞芯微库、第三方开源组件、字体及可选模型各自的条款见[第三方说明](THIRD_PARTY_NOTICES.md)。硬件文档见[幸狐 RV1106](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/)，对讲协议见[探鸽 TiRTC 开发文档](https://docs.tange.ai/products/tirtc/)。

小钛系列其他硬件平台见[利尔达 OpenKit](https://github.com/tangeai/xiaotai-lierda)和[ESP32-S3 / P4](https://github.com/tangeai/xiaotai-esp32)。
