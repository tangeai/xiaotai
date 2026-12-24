# 探鸽小钛 · 开源 AI 音视频固件

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](README.md) · [English](README.en.md)

> **3.0 分支**：本分支开发小钛 3.0。架构以 [架构产品需求文档 v2.1](docs/framework/architecture/prd-framework-architecture.md) 为准（七层与模块依赖矩阵）；开发规范见 [AGENTS.md](AGENTS.md)，参与方式见 [CONTRIBUTING.md](CONTRIBUTING.md)，协作方式见 [docs/collaboration.md](docs/collaboration.md)。下面是现行 2.x 固件的使用说明，照常有效。

用电脑浏览器把开源固件刷到开发板上，就能实现 **微信通话、网页实时看画面与对讲、设备互呼和 AI（人工智能）聊天**。无需先装编译环境，可直接烧录体验，也可从源码开发自己的设备。

![探鸽小钛功能示意：运行小钛固件的设备可接入 AI 聊天、微信通话、设备对讲和远程实时音视频](docs/images/xiaotai.gif)

▶ [观看 B 站演示视频](https://www.bilibili.com/video/BV1JpsP63EhY/) · **快速开始** · 选开发板 → [按板型查看最新正式版并烧录](#烧录) → 配置 Wi-Fi → 绑定设备。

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

| 适配中的开发板 | 型号与平台 | 形态与主要能力 | 下载与指南 |
|---|---|---|---|
| <img src="docs/images/boards/luckfox-pico-ultra-w.png" alt="幸狐 Pico Ultra W 连接方形触摸屏、摄像头和天线" width="180"> | [幸狐 Luckfox Pico Ultra W](boards/luckfox/pico-ultra-w/README.md)<br>Rockchip RV1106 · Buildroot Linux | 720×720 触摸屏、MIS5001 摄像头<br>微信音视频通话、网页看画面对讲、AI 对话、多人对讲 | [官方系统底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing)<br>[下载应用（测试版）](boards/luckfox/pico-ultra-w/download/xiaotai-3.0.0-dev-r9b.zip?raw=true)<br>[烧录指南](boards/luckfox/pico-ultra-w/flash.md) |

查看[完整开发板目录](docs/boards/README.md)，了解各板规格和适配中的嵌入式 Linux 设备。已发布的固件和历史版本见[固件下载](docs/downloads.md)。

以下是实例图片。

<img src="docs/images/boards/example-av-1.webp" alt="微信视频通话中的对端画面" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="微信语音通话中" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI 回复中" width="240">

## 烧录

1. **查找本板最新正式版。** 从上表点对应的「下载固件」，或打开[固件下载页](docs/downloads.md)按型号、PCB 版本和屏幕变体查找。不同板卡可能对应不同的发行版本。
2. **选择芯片平台并连接。** 用支持数据传输的 USB 线连接开发板，关闭占用串口的软件。在电脑上的 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)。ESP32-S3／ESP32-P4 选 **乐鑫 Espressif（ESP32 系列）**，BK7258 选 **博通集成 Beken（BK7258）**。点击 **连接设备**，按上表烧录指南选择串口、进入下载模式。BK7258 首刷前先备份原厂校准数据，避免全片擦除。
3. **选择固件并烧录。** 在 **小钛固件** 中按实物选择 **开发板型号**，例如微雪 P4 选 4.3 寸屏。在 **固件版本** 中选择与下载页一致、带 `· xiaotai` 的正式版。若在线目录缺少本板或对应版本，则从本板下载条目取整片，切到 **本地 BIN** 导入。ESP32-S3／ESP32-P4 选 `_merged.bin`，BK7258 选 `_all-app.bin`。确认整片起始地址为 `0x0`，点击 **开始烧录**。ESP32 整片会覆盖 Wi-Fi 和绑定信息。

![生产网页烧录工具的本地 BIN 界面，显示整片起始地址 0x0](docs/images/flashing/web-flasher-local-bin.png)

图中以 ESP32 系列为例。整片文件从[固件下载页](docs/downloads.md)对应的板卡条目获取。

## 首次体验

1. **配置 Wi-Fi**：烧录重启后连接设备广播的 `XiaoTai-XXXX` 热点（提示无互联网属正常），未自动弹出配网页时访问 `http://192.168.6.1`，提交 2.4 GHz Wi-Fi 密码。
2. **绑定设备**：手机切回外网登录[小钛设备页](https://xiaotai.chat/devices)，在“添加设备”中输入设备显示或播报的 6 位验证码。
3. **开始使用**：在设备端发起 AI 对话或微信通话，在网页设备页打开实时查看与双向对讲。立创·实战派 ESP32-S3 等板卡当前为微信语音通话，摄像头画面用于网页实时查看，各板差异见对应指南。
4. **重置与排查**：更换网络或重新绑定，在触摸屏进入“设备设置 → 重置设备”（无触摸屏见各板指南），不要随意全片擦除。遇到问题先查对应板卡指南的“排查”一节；反馈时请附板卡 ID、固件版本、操作/音视频方向与串口日志。

## 参与

欢迎按自己的方式参与小钛项目：

- **直接烧录体验。** 手里有上表开发板时，可按[烧录步骤](#烧录)选择对应固件。欢迎在 [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions) 晒出你的设备或发帖求助；使用问题请优先发在 Discussions，不要直接堆进 Issues。
- **不改代码也能帮忙**：欢迎补充串口日志、与 PCB 版本一致的板卡实拍照片、烧录排查步骤，或修正中英文文档不一致的地方。
- **提交代码或适配新板**：想改代码可先看标有 [`good first issue`](https://github.com/tangeai/xiaotai/labels/good%20first%20issue) 的任务；想接入新开发板，请按[新增开发板](CONTRIBUTING.md#新增开发板)准备资料并提交登记。

参与项目时请遵守[社区行为准则](CODE_OF_CONDUCT.md#中文)。如需报告安全漏洞，请查看[安全政策](SECURITY.md#中文)。

## 从源码编译

不修改固件时，无需安装开发环境。二次开发先下载源码并查看板卡清单：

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

本仓库各板原生工程使用以下 SDK 和编译器。

| 平台 | 适用开发板 | SDK 与固定提交 | 编译器 |
|---|---|---|---|
| ESP32-S3 | 立创·实战派 ESP32-S3、M5Stack CoreS3-Lite | Espressif ESP-IDF v6.1.1（[`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)） | `xtensa-esp-elf-gcc 15.2.0` |
| ESP32-P4 | 微雪 ESP32-P4 4.3 寸屏 V1.0 | Espressif ESP-IDF v6.1.1（[`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)） | `riscv32-esp-elf-gcc 15.2.0` |
| BK7258 | 立创·实战派 BK7258、觅感 AI 玩具开发板 BK7258 | Beken BK-AVDK SMP `release/v3.1.1.10`（[`398cab2`](https://github.com/bekencorp/bk_avdk_smp/commit/398cab28b938e69ba2071a597daf00845dd080b6)） | `arm-none-eabi-gcc 10.3.1`（`10.3-2021.10`） |

构建 ESP32-S3 或 ESP32-P4 前执行 `. tools/activate_esp_idf.sh`，用 `idf.py --version` 核对。M5 还需按板卡指南选择屏幕变体。
`tools/build.py` 转调对应的原生工程。测试、打包与发布要求见[参与开发](CONTRIBUTING.md)。

## 相关仓库

以下仓库为同一产品的其他硬件线；上表五块开发板的固件下载与开发入口均在本仓库（`tangeai/xiaotai`）：

- 小钛 ESP32：[tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- 小钛 Lierda（利尔达）：[tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## 下一步

- 刷完晒图、配网排查或讨论新板适配：前往 [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions)。
- 了解代码分层、媒体生命周期与贡献规范：见顶部导航中的架构与参与开发文档。

本项目自有源码和文档采用 [MIT License](LICENSE)，第三方依赖与资源详见[第三方资产清单](THIRD_PARTY.md)。
