# 探鸽小钛（XiaoTai）· 开源跨芯片 AI 音视频硬件底座

[快速体验](README.md) · [架构与二次开发](ARCHITECTURE.md) · [参与开发](CONTRIBUTING.md) · [完整文档](docs/README.md)

[中文](README.md) · [English](README.en.md)

[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE) [![v3.0.1](https://img.shields.io/badge/Release-v3.0.1-brightgreen.svg)](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) [![v2.1.6](https://img.shields.io/badge/2.x-v2.1.6-blue.svg)](docs/downloads.md)

**一套 MIT 开源七层架构，覆盖 ESP32 全系（S3 / P4 / C6 / C3 / S31）、BK7258 与 RV1106 Linux。** 支持 **AI（人工智能）实时对话、微信音视频通话、网页实时查看与对讲、多人对讲与设备互呼**；具体可用能力按板卡硬件、网络链路与构建配置裁剪，刷机方式因芯片平台而异。

小钛 3.0 坚持「**机制归底座、策略归产品**」：用 `board.json` 描述硬件事实，用 `product.json` 声明产品策略，一套业务与媒体底座即可驱动小钛、门铃、看护与无屏语音终端。

![探鸽小钛功能示意：运行小钛固件的设备可接入 AI 对话、微信通话、多人对讲和网页实时音视频](docs/images/xiaotai.gif)

▶ [观看 B 站演示视频](https://www.bilibili.com/video/BV1JpsP63EhY/) · **快速通道**：选开发板 → [选择固件并烧录](#烧录) → 联网配网 → 绑定开聊。

### 60 秒按需分流

| 你的目标 | 推荐路径 | 直达入口 |
|---|---|---|
| **我已有开发板（快速刷机）** | `v3.0.1` 正式版覆盖全 10 板；需要 2.x 历史维护稳定版可取 `v2.1` 线 | [v3.0.1 正式版](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [固件下载页](docs/downloads.md) · [烧录步骤](#烧录) |
| **我要选购板卡（10 块板矩阵）** | 按芯片、屏幕、触摸、摄像头、验证状态与烧录方式对比选型 | [完整开发板目录](docs/boards/README.md) · [v3.0.1 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) |
| **我要二次开发 / 移植新板** | 了解七层底座、声明式产品清单或从 2.x 升级到 3.0 | [架构与二次开发](ARCHITECTURE.md) · [2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md) |

### 版本通道一目了然

| 通道 | 当前版本 | 覆盖范围 | 验证状态与适用场景 |
|---|---|---|---|
| **3.0 正式版（Latest）** | [`v3.0.1`](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1)（`3.0.1+build.1000`） | **全 10 块已登记开发板**（ESP32 全系 + BK7258 + RV1106） | **已编译、主机与 CI 已验证**（10 板 12 份资产已通过身份与 SHA-256 核验；微雪 ESP32-P4 4.3C 与立创·实战派 ESP32-S3 **已实板验证**，其余 8 板**待实板验证**（3 台样机覆盖 2 款板型），详见发布说明） → [v3.0.1 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt) |
| **2.x 历史维护稳定版** | `v2.1` 维护线（最新 `v2.1.6`） | 5 块 2.x 已发布开发板 | **已实板验证**（以各板发布记录为准），适合即刷即用与 2.x 维护场景 → [2.x 下载索引](docs/downloads.md#正式稳定版v21-稳定线) |

**在线服务说明**：个人可在 [xiaotai.chat](https://xiaotai.chat) 自助注册并绑定测试设备，当前暂无用量与时长限制；微信通话已由「探鸽小钛」小程序接入，无需个人额外申请资质；也支持对接自有模型接口或自建业务服务器。

## 选择开发板和固件

请按实物型号、PCB（印刷电路板）版本核对开发板；相同芯片的固件不可混用。下表列出 **v3.0.1 正式版覆盖的全部 10 款开发板**；完整发布说明见 [v3.0.1 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1)，更多硬件与验证详情见[完整开发板目录](docs/boards/README.md)。

| 开发板图片 | 型号与 3.0 板卡 ID | 形态与主要能力（按硬件与配置裁剪） | 下载与指南 |
|---|---|---|---|
| <img src="docs/images/boards/lckfb-esp32s3.webp" alt="立创·实战派 ESP32-S3 开发板" width="180"> | 立创·实战派 ESP32-S3<br>PCB V1.0.1 · ESP32-S3<br>`lckfb-szpi-esp32s3` | 320×240 触摸屏 + 摄像头<br>AI 对话、微信通话、网页实时查看与对讲、多人对讲 | [v3.0.1_lckfb-szpi-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_lckfb-szpi-esp32s3_merged.bin)<br>[烧录指南](docs/boards/lckfb-szpi-esp32s3/README.md#烧录) |
| <img src="docs/images/boards/m5stack-cores3-lite.webp" alt="M5Stack CoreS3-Lite 开发板" width="180"> | M5Stack CoreS3-Lite<br>K128-Lite · ESP32-S3<br>`m5stack-cores3-lite` | 320×240 触摸屏 + 摄像头<br>AI 对话、微信通话、网页实时查看与对讲、多人对讲 | [v3.0.1_m5stack-cores3-lite_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_m5stack-cores3-lite_merged.bin)<br>[烧录指南](docs/boards/m5stack-cores3-lite/README.md#烧录) |
| <img src="docs/images/boards/waveshare-esp32p4-touch-lcd-43c-v10.webp" alt="微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 开发板" width="180"> | 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3<br>PCB V1.0 · ESP32-P4<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3 寸 800×480 触摸屏 + 摄像头<br>双向音视频通话、网页实时查看与对讲、AI 对话、多人对讲 | [v3.0.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin)<br>[烧录指南](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md#烧录) |
| <img src="docs/images/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5.webp" alt="微雪 ESP32-P4-WIFI6-Touch-LCD-3.5 开发板" width="180"> | 微雪 ESP32-P4-WIFI6-Touch-LCD-3.5<br>rev3 · ESP32-P4<br>`waveshare-esp32-p4-wifi6-touch-lcd-3-5` | 3.5 寸 480×320 触摸屏 + 摄像头<br>双向音视频通话、网页实时查看与对讲、AI 对话、多人对讲 | [v3.0.1_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin)<br>[烧录指南](docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md#烧录) |
| <img src="docs/images/boards/waveshare-esp32-c6-touch-amoled-1-8-v2.webp" alt="微雪 ESP32-C6-Touch-AMOLED-1.8 V2 开发板" width="180"> | 微雪 ESP32-C6-Touch-AMOLED-1.8 V2<br>硬件 V2 · ESP32-C6<br>`waveshare-esp32-c6-touch-amoled-1-8-v2` | 1.8 寸 AMOLED 触摸屏（无摄、无 PSRAM）<br>T1 轻量形态，配网、绑定与触控显示（无实时查看） | [v3.0.1_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin)<br>[烧录指南](docs/boards/waveshare-esp32-c6-touch-amoled-1-8-v2/README.md#烧录) |
| <img src="docs/images/boards/xmini-c3-v3.webp" alt="Xmini-C3 V3 开发板" width="180"> | Xmini-C3 V3<br>V3 接线 · ESP32-C3<br>`xmini-c3-v3` | 128×64 单色 OLED + 单键（无摄、无触摸）<br>T1 基础形态，单键与状态屏交互（无实时查看） | [v3.0.1_xmini-c3-v3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_xmini-c3-v3_merged.bin)<br>[烧录指南](docs/boards/xmini-c3-v3/README.md#烧录) |
| <img src="docs/images/boards/espressif-esp-mosaico-v3.webp" alt="乐鑫 ESP-Mosaico ESP32-S31 开发板" width="180"> | 乐鑫 ESP-Mosaico<br>V1.0 / V1.2 · ESP32-S31<br>`espressif-esp-mosaico-v3` | 480×480 AMOLED 触摸屏 + 单键（无摄）<br>AI 对话、微信/设备通话（可单向接收视频）、多人对讲 | [v3.0.1_espressif-esp-mosaico-v3_app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_espressif-esp-mosaico-v3_app.bin) · [v3.0.1_espressif-esp-mosaico-v3.irisfw](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_espressif-esp-mosaico-v3.irisfw)<br>[烧录指南](docs/boards/espressif-esp-mosaico-v3/README.md#烧录) |
| <img src="docs/images/boards/lckfb-bk7258.webp" alt="立创·实战派 BK7258 开发板" width="180"> | 立创·实战派 BK7258<br>BK7258 双核<br>`lckfb-bk7258` | 触摸屏 + 按键 + 摄像头<br>AI 对话、微信通话、网页实时查看与对讲、多人对讲 | [v3.0.1_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_lckfb-bk7258_all-app.bin)<br>[烧录指南](docs/boards/lckfb-bk7258/README.md#烧录) |
| <img src="docs/images/boards/mgkfb-bk7258.webp" alt="觅感 AI 玩具开发板 BK7258 双屏眼睛" width="180"> | 觅感 AI 玩具开发板 BK7258<br>双屏眼睛 · 8 MiB Flash<br>`mgkfb-bk7258` | 双屏眼睛 + 实体按键 + 可选摄像头<br>AI 对话、微信通话、多人对讲（网页管理）、网页实时查看与对讲（装摄时） | [v3.0.1_mgkfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_mgkfb-bk7258_all-app.bin)<br>[烧录指南](docs/boards/mgkfb-bk7258/README.md#烧录) |
| <img src="docs/images/boards/luckfox-pico-ultra-w.webp" alt="幸狐 Luckfox Pico Ultra W 开发板、触摸屏和摄像头" width="180"> | 幸狐 Luckfox Pico Ultra W<br>Rockchip RV1106 · Buildroot Linux<br>`luckfox-pico-ultra-w` | 720×720 触摸屏 + MIS5001 摄像头<br>微信音视频通话、网页看画面对讲、AI 对话、多人对讲 | [v3.0.1 正式版](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) · [源码编译](boards/luckfox/pico-ultra-w/download/README.md#从源码编译)<br>[烧录指南](boards/luckfox/pico-ultra-w/flash.md) |

> **幸狐首装包**：符合前提的 `luckfox-pico-ultra-w` 设备可下载 [v3.0.1_luckfox-pico-ultra-w_usb.zip](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_luckfox-pico-ultra-w_usb.zip)（3,746,400 B），仅用于 Windows ADB 首装。
>
> **全量校验清单**：下载后请用 [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt)（1,178 B，SHA-256 `787106db047c971103f4f2ffc097126c143979b84d075f7b77cadfea66034884`）逐一核对 SHA-256。

### 2.x 稳定版历史维护（5 块已发布开发板）

如需开箱即刷 `v2.1` 历史稳定版，请对照下表直达[固件下载页](docs/downloads.md#正式稳定版v21-稳定线)。立创·实战派 ESP32-S3 的 2.x 独立工程使用旧 ID `lckfb-esp32s3`（3.0 共享工程为 `lckfb-szpi-esp32s3`），跨代切换前请先看[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md)。

| 型号与 2.x 板卡 ID | 2.x 稳定版主要能力 | 2.x 下载与指南 |
|---|---|---|
| 立创·实战派 ESP32-S3（PCB V1.0.1）<br>`lckfb-esp32s3` | 320×240 触摸屏<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#lckfb-esp32s3)<br>[烧录指南](docs/boards/lckfb-esp32s3/README.md#烧录) |
| 立创·实战派 BK7258<br>`lckfb-bk7258` | 触摸屏 + 按键<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#lckfb-bk7258)<br>[烧录指南](docs/boards/lckfb-bk7258/README.md#烧录) |
| 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3（PCB V1.0）<br>`waveshare-esp32p4-touch-lcd-43c-v10` | 4.3 寸 800×480 触摸屏<br>微信音视频通话、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#waveshare-esp32p4-touch-lcd-43c-v10)<br>[烧录指南](docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md#烧录) |
| M5Stack CoreS3-Lite（K128-Lite · ILI9342C）<br>`m5stack-cores3-lite` | 320×240 触摸屏<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话、多人对讲 | [下载固件](docs/downloads.md#m5stack-cores3-lite)<br>[烧录指南](docs/boards/m5stack-cores3-lite/README.md#烧录) |
| 觅感 AI 玩具开发板 BK7258（8 MiB Flash）<br>`mgkfb-bk7258` | 双屏眼睛 + 实体按键<br>微信通话（画面只从设备传到手机）、网页看画面对讲、AI 对话 | [下载固件](docs/downloads.md#mgkfb-bk7258)<br>[烧录指南](docs/boards/mgkfb-bk7258/README.md#烧录) |

实拍场景示例：

<img src="docs/images/boards/example-av-1.webp" alt="微信视频通话中的对端画面" width="240"> <img src="docs/images/boards/example-av-2.webp" alt="微信语音通话中" width="240"> <img src="docs/images/boards/example-av-3.webp" alt="AI 对话回复界面" width="240">

## 烧录

不同芯片平台的刷机工具与分区保护要求不同。开始前先确认目标版本（`v3.0.1` 正式版或 2.x 历史维护稳定版），并核对[固件下载页安全须知](docs/downloads.md#烧录前安全须知)。

1. **获取并校验固件。** `v3.0.1` 正式版从上方板卡表或 [v3.0.1 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) 下载，并按 [v3.0.1_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.1/v3.0.1_SHA256SUMS.txt) 执行 `shasum -a 256 -c v3.0.1_SHA256SUMS.txt` 核验 SHA-256；2.x 历史维护稳定版从[固件下载页](docs/downloads.md#正式稳定版v21-稳定线)获取。
2. **连接设备并做好备份。** 用数据线连接开发板并关闭占用串口的终端。按芯片平台选择对应工具与保护策略，切勿盲目全片擦除。
3. **按芯片平台写入。**
   - **ESP32-S3 / P4 / C6 / C3 整片**：可用[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)（Chrome / Edge，选 **乐鑫 Espressif** → **本地 BIN**）或 `esptool` 写入 `_merged.bin`，起始地址 `0x0`。写入会覆盖 NVS（非易失性存储）中的 Wi-Fi 与绑定信息；微雪 P4 4.3 寸首次开机更新板载 C6 期间切勿断电。
   - **ESP32-S31（`espressif-esp-mosaico-v3`）**：**严禁从 `0x0` 整片烧录或全片擦除**，必须保留前 2 MiB 出厂系统，仅写应用槽 `0x210000`（`_app.bin`）或通过 Vibe Mode（≥0.2.0）安装 `.irisfw`。
   - **BK7258**：首刷请使用 **BKFIL**（并先备份原厂 RF 射频校准数据，切勿全片擦除），写入 `_all-app.bin` 起始地址 `0x0`；在线目录已支持的稳定版亦可使用网页烧录工具（选 **博通集成 Beken**）。
   - **RV1106 Linux（`luckfox-pico-ultra-w`）**：按[幸狐安装指南](boards/luckfox/pico-ultra-w/flash.md)在原厂 Buildroot 250607 基础上通过 **Windows ADB** 执行首装（先运行 `install.cmd check`）；已有小钛升级须使用完整 `.tar`，切勿使用网页烧录工具。

![生产网页烧录工具的本地 BIN 界面，显示整片起始地址 0x0](docs/images/flashing/web-flasher-local-bin.png)

上图以 ESP32 系列本地整片烧录为例。完整镜像、版本说明与校验入口见 [v3.0.1 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.1) 与[固件下载页](docs/downloads.md)。

## 首次体验

1. **联网与配网**：
   - **启用 AP 配网门户的板卡（默认）**：首次无网启动后，用手机连接设备广播的开放热点 `XiaoTai-XXXX`（提示「无互联网」属正常，屏上不显示配网二维码）。热点就绪且板卡具备本地提示音时，小钛默认配置会播报语音「已进入配网模式，请连接小钛热点」。在自动弹出的配网页选择要连接的 2.4 GHz Wi-Fi 并输入密码；未自动弹出时用浏览器打开 `http://192.168.6.1`。
   - **特殊板卡例外**：`espressif-esp-mosaico-v3`（ESP32-S31）默认关闭 AP 门户与串口配网，沿用 NVS 已存网络或 Vibe Mode `sysmeta` 只读回退；`luckfox-pico-ultra-w`（RV1106）开机后在屏幕上直接选择 Wi-Fi。
2. **绑定账号**：设备连上网络后，手机恢复外网并打开[小钛设备页](https://xiaotai.chat/devices)，扫描屏幕显示的设备绑定二维码（与微信联系人授权码用途独立）或在「添加设备」中输入 6 位数字验证码（保留前导零）；无屏设备会语音播报验证码，无需看屏。
3. **开始对话与通话**：
   - 在支持语音的设备端发起 **AI 对话**；带摄像头的板卡可在网页设备页打开 **实时查看与双向对讲**。无摄像头板卡在构建期自动裁剪实时查看，但这不代表不能在通话中单向接收远端视频画面。
   - 在「探鸽小钛」小程序授权微信联系人后，即可互打微信通话或发起设备互呼。3.0 小钛默认配置（`companion`）下，实体快捷键默认发起**微信语音呼叫**；触摸屏进入联系人详情可按需选择语音或视频。微信与设备互呼依据双方收发能力协商纯语音、单向视频或双向视频，能力不匹配时按产品策略回落语音。
4. **切换网络、重置与排查**：
   - 仅需更换 Wi-Fi 时，请在设备设置中选择**「重新配网」**（仅切换网络，保留设备身份与绑定关系）。
   - 仅当明确需要清空设备身份、Wi-Fi 凭据与本机设置时，才选择**「重置设备」**；无屏或按键设备按对应[板卡指南](docs/boards/README.md)操作按键重配网或救援复位，避免随意全片擦除。
   - 遇到故障先查[文档中心排障索引](docs/README.md#故障排查与串口诊断)；反馈问题请附板卡 ID、固件版本、操作方向与脱敏串口日志。

## 从源码编译

只体验固件无需安装工具链。按 `v3.0.1` 正式版复现构建或进行 3.0 二次开发时，先拉取源码、检出 `v3.0.1` 标签并核对已注册板卡清单：

```bash
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
git checkout v3.0.1
python3 tools/build.py --list-boards
python3 tools/build.py --validate
```

首次编译 ESP32 系列前，先按芯片准备固定版本的 ESP-IDF v6.1.1（Linux / macOS 可执行 `bash tools/setup_esp_idf.sh esp32s3`，参数支持 `esp32s3`、`esp32p4` 或 `all`；Windows 或其他芯片请使用乐鑫 EIM 安装 ESP-IDF v6.1.1）。

所有平台统一通过 `tools/build.py` 调度原生构建。3.0 ESP32 共享工程默认不含预编译 TiRTC（实时音视频传输）库；需要 AI 对话、通话与实时查看时，先按芯片拉取一次官方库，再激活环境并构建（以 3.0 `m5stack-cores3-lite` 为例）：

```bash
bash tools/setup_esp_idf.sh esp32s3   # 首次安装 ESP-IDF v6.1.1；已安装或使用 EIM 时可跳过
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board m5stack-cores3-lite --out output/m5 --dry-run
python3 tools/build.py --board m5stack-cores3-lite --out output/m5
```

> **注意**：立创·实战派 ESP32-S3 的 3.0 共享工程板卡 ID 为 `lckfb-szpi-esp32s3`（`lckfb-esp32s3` 仅对应 2.x 独立工程，详见[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md#全量板卡-id-与工程目录对照)）。`--out` 仅适用于 ESP-IDF 共享工程；ESP-IDF 与 BK7258 可追加 `--product <product-id>`（如 `companion`、`doorbell`、`elderly-care`、`voice-companion`），`luckfox-pico-ultra-w` 当前仅支持默认产品（勿传 `--product`）。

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

本仓库（`tangeai/xiaotai`）承接上述全系开发板的 3.0 跨芯片底座与 2.x 历史维护稳定版；同系列其他独立硬件仓库：

- 小钛 ESP32 独立线：[tangeai/xiaotai-esp32](https://github.com/tangeai/xiaotai-esp32)
- 小钛 Lierda（利尔达）：[tangeai/xiaotai-lierda](https://github.com/tangeai/xiaotai-lierda)

## 下一步

- **查全量资料**：前往[文档中心](docs/README.md)按「新手上手 / 故障排查 / 产品交互 / 架构移植 / 参与贡献」浏览。
- **从 2.x 升级到 3.0**：阅读[2.x 到 3.0 迁移指南](docs/migration/2.x-to-3.0.md)，核对板卡 ID、分区变化与回退条件。
- **深入了解架构与产品策略**：阅读[架构与二次开发](ARCHITECTURE.md)、[产品配置目录](products/README.md)与[架构产品需求文档 PRD v2.1](docs/framework/architecture/prd-framework-architecture.md)。

本项目自有源码和文档采用 [MIT License](LICENSE)，第三方依赖与资源详见[第三方资产清单](THIRD_PARTY.md)。
