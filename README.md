# 探鸽小钛 · 开源 AI 音视频固件

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](README.md) · [English](README.en.md)

小钛提供 **微信通话、网页实时看画面与对讲、设备互呼和 AI（人工智能）聊天**。ESP32 和 BK7258 可通过电脑浏览器烧录已发布的固件。幸狐 Pico Ultra W（RV1106）从源码构建小钛应用并安装到 Buildroot Linux。

![探鸽小钛功能示意：运行小钛固件的设备可接入 AI 聊天、微信通话、设备对讲和远程实时音视频](docs/images/xiaotai.gif)

▶ [观看 B 站演示视频](https://www.bilibili.com/video/BV1JpsP63EhY/) · [ESP32 / BK7258 网页烧录](https://xiaotai.chat/web-flasher/) · [RV1106 烧录与安装](docs/boards/rv1106/README.md#烧录)

**在线服务说明**：个人可在 [xiaotai.chat](https://xiaotai.chat) 自助注册并绑定设备，测试设备当前暂无用量与时长限制；微信语音通话已由「探鸽小钛」小程序接入，无需个人额外申请资质；也支持更换自有模型接口或自建业务服务器。

## 选择开发板和固件

按实物型号、PCB（印刷电路板）版本和屏幕变体选板；同一芯片的固件不能随意混用。

| 开发板图片 | 型号与板卡 ID | 形态与主要能力 | 下载与指南 |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="立创·实战派 ESP32-S3 开发板" width="180"> | 立创·实战派 ESP32-S3<br>PCB V1.0.1<br>`lckfb-esp32s3` | 320×240 触摸屏<br>微信语音通话、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#lckfb-esp32s3)<br>[烧录指南](docs/boards/lckfb-esp32s3/README.md#烧录) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="立创·实战派 BK7258 开发板" width="180"> | 立创·实战派 BK7258<br>`lckfb-bk7258` | 触摸屏 + 按键<br>微信语音通话、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#lckfb-bk7258)<br>[烧录指南](docs/boards/lckfb-bk7258/README.md#烧录) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 开发板" width="180"> | 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3 寸 800×480 触摸屏<br>微信音视频通话、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[烧录指南](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md#烧录) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite 开发板" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ILI9342C 屏幕<br>`m5stack-cores3-lite` | 320×240 触摸屏<br>微信语音通话、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#m5stack-cores3-lite)<br>[烧录指南](docs/boards/m5stack-cores3-lite/README.md#烧录) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="觅感 AI 玩具开发板 BK7258 双屏眼睛" width="180"> | 觅感 AI 玩具开发板 BK7258<br>双屏眼睛 · 8 MiB Flash<br>`mgkfb-bk7258` | 双屏眼睛 + 实体按键<br>微信语音通话、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#mgkfb-bk7258)<br>[烧录指南](docs/boards/mgkfb-bk7258/README.md#烧录) |
| <img src="firmware/rk/rv1106/luckfox-pico-ultra-w/docs/assets/luckfox-pico-ultra-w.png" alt="幸狐 Luckfox Pico Ultra W 实物" width="180"> | 幸狐 Luckfox Pico Ultra W<br>Rockchip RV1106<br>`rv1106` | 720×720 触摸屏、MIS5001 摄像头<br>网页实时查看、AI 对话 | [从源码编译](docs/boards/rv1106/README.md#编译)<br>[烧录与安装](docs/boards/rv1106/README.md#烧录) |

完整规格与历史版本见[完整开发板目录](docs/boards/README.md)与[固件下载](docs/downloads.md)。

以下是实例图片。

<img src="docs/images/boards/example-av-1.webp" alt="微信视频通话中的对端画面" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="微信语音通话中" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI 回复中" width="240">

## 烧录

RV1106 首次使用幸狐工具烧录 Buildroot Linux，再通过 USB ADB 安装小钛应用。日常应用更新也通过 ADB。 [RV1106 烧录与安装](docs/boards/rv1106/README.md#烧录)

ESP32 和 BK7258 可用电脑上的 Chrome 或 Edge 直接烧录（通常约 2~3 分钟）：

1. 用支持数据传输的 USB 线连接开发板与电脑，关闭占用串口的终端软件。
2. 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)，选择芯片平台并点击 **连接设备** 选中串口。
3. 在 **小钛固件** 中选中对应板型与当前正式版（如 `v1.2.0`），确认起始地址为 `0x0` 后点击 **开始烧录**。

![小钛网页烧录与串口日志工作台（以立创·实战派 ESP32-S3 选择 v1.2.0 · xiaotai 为例）](docs/images/flashing/xiaotai-lckfb-esp32s3.png)

ESP32 和 BK7258 的 USB 接口与下载模式见上表烧录指南。已有发布镜像时可选 **本地 BIN**（ESP32 选 `_merged.bin`，BK7258 选 `_all-app.bin`，均从 `0x0` 写入）。ESP32 完整镜像会覆盖 Wi-Fi 和绑定信息；BK7258 首次烧录前请备份原厂校准资料，避免全片擦除。

## 首次体验

1. **配置 Wi-Fi**。ESP32 和 BK7258 启动后，连接设备广播的 `XiaoTai-XXXX` 热点（提示无互联网属正常）。配网页未自动打开时访问 `http://192.168.6.1`，提交 2.4 GHz Wi-Fi 密码。RV1106 在触屏首页点 Wi-Fi 图标配网。 [RV1106 首次使用](docs/boards/rv1106/README.md#首次使用)
2. **绑定设备**：手机切回外网登录[小钛设备页](https://xiaotai.chat/devices)，在“添加设备”中输入设备显示或播报的 6 位验证码。
3. **开始使用**：在设备端发起 AI 对话或微信通话，在网页设备页打开实时查看与双向对讲。立创·实战派 ESP32-S3 等板卡当前为微信语音通话，摄像头画面用于网页实时查看，各板差异见对应指南。
4. **重置与排查**。更换网络、重新绑定或排查故障时，按对应板卡指南操作。反馈时请附板卡 ID、固件或应用版本、操作步骤、音视频方向和设备日志。

## 参与

欢迎按自己的方式参与小钛项目：

- **体验小钛**。按上表的板卡指南烧录固件或安装应用。欢迎在 [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions) 晒出你的设备或发帖求助；使用问题请优先发在 Discussions，不要直接堆进 Issues。
- **不改代码也能帮忙**：欢迎补充串口日志、与 PCB 版本一致的板卡实拍照片、烧录排查步骤，或修正中英文文档不一致的地方。
- **提交代码或适配新板**：想改代码可先看标有 [`good first issue`](https://github.com/tangeai/xiaotai/labels/good%20first%20issue) 的任务；想接入新开发板，请按[新增开发板](CONTRIBUTING.md#新增开发板)准备资料并提交登记。

## 从源码编译

二次开发先下载源码。构建 RV1106 时，克隆后切换到 `feat/rv1106-linux-app`（`git switch feat/rv1106-linux-app`），再查看板卡清单。

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

按目标[开发板指南](docs/boards/README.md)安装工具链与依赖，再从仓库根目录执行：

```bash
# 将 <board-id> 替换为上表中的板卡 ID
python3 tools/build.py --board <board-id> --dry-run
python3 tools/build.py --board <board-id>
```

ESP32-S3 / ESP32-P4 使用 **ESP-IDF v6.1.1**；构建前执行 `. tools/activate_esp_idf.sh`，
用 `idf.py --version` 核对。M5 还需按板卡指南选择屏幕变体。

RV1106 按 [RV1106 编译指南](docs/boards/rv1106/README.md#环境与依赖)准备 SDK 后，运行 `python3 tools/build.py --board rv1106`，生成可用 ADB 安装的应用包。

`tools/build.py` 是统一构建入口，转调各板原生工程；ESP-IDF 与 Beken 使用独立的
SDK（软件开发工具包）和工具链。测试、打包与发布要求见[参与开发](CONTRIBUTING.md)。

## 相关仓库

上表开发板的开发入口均在本仓库。其他硬件线的项目见下方。

- 小钛 ESP32：[tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- 小钛 Lierda（利尔达）：[tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## 下一步

- 刷完晒图、配网排查或讨论新板适配：前往 [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions)。
- 了解代码分层、媒体生命周期与贡献规范：见顶部导航中的架构与参与开发文档。

本项目自有源码和文档采用 [MIT License](LICENSE)，第三方依赖与资源详见[第三方资产清单](THIRD_PARTY.md)。
