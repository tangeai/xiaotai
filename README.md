# 探鸽小钛（XiaoTai）· 开源跨芯片 AI 音视频硬件底座

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](README.md) · [English](README.en.md)

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE) [![Latest Stable](https://img.shields.io/badge/Stable-v2.1.6-brightgreen.svg)](docs/downloads.md) [![3.0 Pre-release](https://img.shields.io/badge/3.0%20Track-10%20Boards-orange.svg)](https://github.com/tangeai/xiaotai/releases)

**一套 MIT 开源七层架构，跑通 ESP32 全系（S3 / P4 / C6 / C3 / S31）、BK7258 与 RV1106 Linux。** 无需先配开发环境，打开浏览器即可刷入开源固件，原生获得 **AI（人工智能）实时对话、微信音视频通话、网页实时查看与对讲、多人对讲与设备互呼**。

小钛 3.0 坚持「**机制归底座、策略归产品**」：用 `board.json` 描述硬件事实，用 `product.json` 声明产品策略，一套业务与媒体底座即可驱动桌面伴侣、门铃、看护与无屏语音终端。

![探鸽小钛功能示意：运行小钛固件的设备可接入 AI 对话、微信通话、多人对讲和网页实时音视频](docs/images/xiaotai.gif)

▶ [观看 B 站演示视频](https://www.bilibili.com/video/BV1JpsP63EhY/) · **快速通道**：选开发板 → [选择固件并烧录](#烧录) → 手机配网 → 绑定开聊。

### 60 秒按需分流

| 你的目标 | 推荐路径 | 直达入口 |
|---|---|---|
| **我已有开发板（3 分钟刷机）** | 稳定版即刷即用；想抢先体验 3.0 架构则取预发布候选 | [固件下载（稳定版 + 3.0 候选）](docs/downloads.md) · [烧录步骤](#烧录) |
| **我要选购板卡（10 块板矩阵）** | 按芯片、屏幕、触摸、摄像头、验证状态与供电形态对比选型 | [完整开发板目录](docs/boards/README.md) · [3.0 发布频道](https://github.com/tangeai/xiaotai/releases) |
| **我要二次开发 / 移植新板** | 了解七层底座、声明式产品清单或从 2.x 升级到 3.0 | [架构与二次开发](ARCHITECTURE.md) · [2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md) |

### 版本通道一目了然

| 通道 | 当前版本 | 覆盖范围 | 验证状态与适用场景 |
|---|---|---|---|
| **正式稳定版** | `v2.1` 稳定线（最新 `v2.1.6`） | 5 块已发布开发板 | **已实板验证**（以各板发布记录为准），适合即刷即用与日常稳定运行 → [固件下载](docs/downloads.md) |
| **3.0 预发布候选** | `v3.0.0-rc.*`（最新见 Releases） | **全 10 块开发板**（ESP32 全系 + BK7258 + RV1106） | **待实板验证**（已完成隔离构建与主机验包），适合体验 3.0 底座与二次开发 → [3.0 候选说明](docs/downloads.md#30-预发布候选全-10-板) |

**在线服务说明**：个人可在 [xiaotai.chat](https://xiaotai.chat) 自助注册并绑定测试设备，当前暂无用量与时长限制；微信通话已由「探鸽小钛」小程序接入，无需个人额外申请资质；也支持对接自有模型接口或自建业务服务器。

## 选择开发板和固件

请按实物型号、PCB（印刷电路板）版本核对开发板；相同芯片的固件不可混用。下表精选 **5 块已有稳定正式版的开发板**与 **1 块 Linux 视觉开发板**，更多 3.0 新增板卡（含 ESP32-P4 小屏、ESP32-C6、ESP32-C3 与 ESP32-S31）请看[完整开发板目录](docs/boards/README.md)。

| 开发板图片 | 型号与板卡 ID | 形态与主要能力 | 下载与指南 |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="立创·实战派 ESP32-S3 开发板" width="180"> | 立创·实战派 ESP32-S3<br>PCB V1.0.1（2.x 稳定 ID）<br>`lckfb-esp32s3` | 320×240 触摸屏<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#lckfb-esp32s3)<br>[烧录指南](docs/boards/lckfb-esp32s3/README.md#烧录) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="立创·实战派 BK7258 开发板" width="180"> | 立创·实战派 BK7258<br>BK7258 双核<br>`lckfb-bk7258` | 触摸屏 + 按键<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#lckfb-bk7258)<br>[烧录指南](docs/boards/lckfb-bk7258/README.md#烧录) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 开发板" width="180"> | 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3 寸 800×480 触摸屏<br>微信音视频通话、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[烧录指南](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md#烧录) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite 开发板" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ILI9342C 屏幕<br>`m5stack-cores3-lite` | 320×240 触摸屏<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#m5stack-cores3-lite)<br>[烧录指南](docs/boards/m5stack-cores3-lite/README.md#烧录) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="觅感 AI 玩具开发板 BK7258 双屏眼睛" width="180"> | 觅感 AI 玩具开发板 BK7258<br>双屏眼睛 · 8 MiB Flash<br>`mgkfb-bk7258` | 双屏眼睛 + 实体按键<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#mgkfb-bk7258)<br>[烧录指南](docs/boards/mgkfb-bk7258/README.md#烧录) |
| <img src="docs/images/boards/luckfox-pico-ultra-w.webp" alt="幸狐 Luckfox Pico Ultra W 开发板、触摸屏和摄像头" width="180"> | 幸狐 Luckfox Pico Ultra W<br>Rockchip RV1106 · Buildroot Linux<br>`luckfox-pico-ultra-w` | 720×720 触摸屏 + MIS5001 摄像头<br>微信音视频通话、网页看画面对讲、AI 对话、多人对讲 | [源码编译](boards/luckfox/pico-ultra-w/download/README.md#从源码编译)<br>[烧录指南](boards/luckfox/pico-ultra-w/flash.md) |

> **选型与升级提示**：立创·实战派 ESP32-S3 的 2.x 稳定工程与 3.0 共享工程使用不同板卡 ID，请先核对[完整开发板目录](docs/boards/README.md)或[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md)，避免误刷或误编。

实拍场景示例：

<img src="docs/images/boards/example-av-1.webp" alt="微信视频通话中的对端画面" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="微信语音通话中" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI 对话回复界面" width="240">

## 烧录

不同芯片平台的烧录工具与数据保护要求不同。开始前，请先确认你准备刷入的是 **2.x 稳定版**还是 **3.0 预发布候选**，并核对[固件下载页](docs/downloads.md)上的安全须知。

1. **选择目标固件。** 在[固件下载页](docs/downloads.md)找到本板的最新稳定版，或前往 [GitHub Releases](https://github.com/tangeai/xiaotai/releases) 获取对应 3.0 候选交付包与 `SHA256SUMS.txt` 校验文件。
2. **连接设备并做好备份。** 用数据线连接开发板并关闭占用串口的终端。在电脑 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)：ESP32 系列选 **乐鑫 Espressif**，BK7258 选 **博通集成 Beken**。BK7258 首刷前务必备份原厂 RF（射频）校准数据，切勿全片擦除。
3. **按芯片平台写入。** 在线目录已有对应稳定版时，直接选 **小钛固件**；刷入本地下载的完整包或 3.0 候选包时，切到 **本地 BIN** 并核对起始地址。
   - **ESP32-S3 / P4 / C6 / C3 整片**：选 `_merged.bin`，起始地址 `0x0`。写入会覆盖 NVS（非易失性存储）中的 Wi-Fi 与绑定信息；微雪 P4 4.3 寸首次开机更新板载 C6 期间切勿断电。
   - **ESP32-S31**：**严禁从 `0x0` 整片烧录或全片擦除**，必须按[下载页安全须知](docs/downloads.md#烧录前安全须知)只写应用槽或通过 Vibe Mode 安装。
   - **BK7258**：选 `_all-app.bin`，起始地址 `0x0`，保留原厂校准区。
   - **RV1106 Linux**：按[幸狐安装指南](boards/luckfox/pico-ultra-w/flash.md)通过 Windows ADB（安卓调试桥）执行首装，切勿用网页烧录工具。

![生产网页烧录工具的本地 BIN 界面，显示整片起始地址 0x0](docs/images/flashing/web-flasher-local-bin.png)

上图以 ESP32 系列本地整片烧录为例。完整镜像与校验入口见[固件下载页](docs/downloads.md)。

## 首次体验

1. **连接热点配网**：重启后用手机连接设备广播的开放热点 `XiaoTai-XXXX`（提示“无互联网”属正常）。若未自动弹出配网页，在浏览器访问 `http://192.168.6.1`，提交 2.4 GHz Wi-Fi 账号密码。
2. **绑定账号**：手机恢复外网后打开[小钛设备页](https://xiaotai.chat/devices)，扫描屏幕二维码或在“添加设备”中输入设备显示或播报的 6 位验证码（保留前导零）。
3. **开始对话与通话**：
   - 在设备端发起 **AI 对话**，或在网页设备页打开 **实时查看与双向对讲**。
   - 在「探鸽小钛」小程序授权微信联系人后，即可互打微信通话。3.0 默认伴侣配置下，实体快捷键默认发起**微信语音呼叫**；触摸屏进入联系人详情可按需选择语音或视频，对端或本机不支持视频时自动回落语音。各板双向/单向视频能力以对应板卡指南为准。
4. **重置与排查**：更换网络或重新绑定，优先在设备设置里执行重置（无屏或按键设备见对应板卡指南），避免随意全片擦除。遇到故障先查[文档中心排障索引](docs/README.md#故障排查与串口诊断)；反馈问题请附板卡 ID、固件版本、操作方向与脱敏串口日志。

## 从源码编译

只体验固件无需安装工具链。进行 3.0 二次开发或定制产品时，先拉取源码并核对已注册板卡清单：

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

所有平台统一通过 `tools/build.py` 调度原生构建。3.0 ESP32 共享工程默认不包含预编译的 TiRTC（实时音视频传输）库；需要 AI 对话、通话与实时查看时，先按芯片拉取一次官方库，再执行构建（以 3.0 `m5stack-cores3-lite` 为例）：

```bash
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --out output/m5 --dry-run
python3 tools/build.py --board m5stack-cores3-lite --out output/m5
```

> **注意**：上表中的 `lckfb-esp32s3` 对应立创·实战派 ESP32-S3 的 **2.x 独立工程**。要基于 3.0 共享工程构建该板，请从[完整开发板目录](docs/boards/README.md)或[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md#全量板卡-id-与工程目录对照)查找 3.0 板卡 ID；`--out` 仅适用于 ESP-IDF 共享工程；ESP-IDF 与 BK7258 可追加 `--product <product-id>`（如 `companion`、`doorbell`、`elderly-care`、`voice-companion`），`luckfox-pico-ultra-w` 当前仅支持默认产品（勿传 `--product`）。

各平台固定 SDK（软件开发工具包）与编译器如下，完整板级依赖请看[完整开发板目录](docs/boards/README.md)：

| 平台 | 适用芯片 | SDK 与基线 | 编译器 |
|---|---|---|---|
| ESP-IDF 共享工程 | ESP32-S3 / P4 / C6 / C3 / S31 | Espressif ESP-IDF v6.1.1（[`051e4c4`](https://github.com/espressif/esp-idf/commit/051e4c4eb20346e043cdd47bc388fde75ff8af63)） | `xtensa-esp-elf-gcc 15.2.0` / `riscv32-esp-elf-gcc 15.2.0` |
| Beken 共享工程 | BK7258 | Beken BK-AVDK SMP `release/v3.1.1.10`（[`398cab2`](https://github.com/bekencorp/bk_avdk_smp/commit/398cab28b938e69ba2071a597daf00845dd080b6)） | `arm-none-eabi-gcc 10.3.1`（`10.3-2021.10`） |
| Linux 工程 | RV1106 | Buildroot 250607 系统底包 | Luckfox RV1106 交叉工具链（见本板指南） |

构建 ESP32 工程前在仓库根目录运行 `. tools/activate_esp_idf.sh`，并用 `idf.py --version` 核对版本。主机回归测试、边界检查与发布流程见[参与开发](CONTRIBUTING.md)。

## 参与与相关仓库

欢迎以最适合你的方式加入社区：

- **体验与交流**：欢迎在 [GitHub Discussions](https://github.com/tangeai/xiaotai/discussions) 晒图、交流配网排查或讨论新板适配；使用咨询请优先发在 Discussions。
- **不改代码也能贡献**：欢迎补充脱敏串口日志、与 PCB 版本匹配的实拍图、烧录排障经验，或修正中英文文档差异。
- **提交代码或适配新板**：浏览 [`good first issue`](https://github.com/tangeai/xiaotai/labels/good%20first%20issue)，或按[新增开发板](CONTRIBUTING.md#新增开发板)登记新硬件。参与项目请遵守[社区行为准则](CODE_OF_CONDUCT.md#中文)，漏洞请按[安全政策](SECURITY.md#中文)私下报告。

本仓库（`tangeai/xiaotai`）承接上述全系开发板的 2.x 稳定版与 3.0 跨芯片底座；同系列其他独立硬件仓库：

- 小钛 ESP32 独立线：[tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- 小钛 Lierda（利尔达）：[tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## 下一步

- **查全量资料**：前往[文档中心](docs/README.md)按「新手上手 / 故障排查 / 产品交互 / 架构移植 / 参与贡献」浏览。
- **从 2.x 升级到 3.0**：阅读[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md)，核对板卡 ID、分区变化与回退条件。
- **深入了解架构与产品策略**：阅读[架构与二次开发](ARCHITECTURE.md)、[产品配置目录](products/README.md)与[架构产品需求文档 PRD v2.1](docs/framework/architecture/prd-framework-architecture.md)。

本项目自有源码和文档采用 [MIT License](LICENSE)，第三方依赖与资源详见[第三方资产清单](THIRD_PARTY.md)。
