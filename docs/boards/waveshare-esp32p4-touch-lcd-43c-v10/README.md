# 微雪 ESP32-P4-WIFI6-Touch-LCD-4.3

[3.0 AT 串口速查](AT.md) · [分版本串口手册](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md) · [正式版下载与发布说明](../../downloads.md#waveshare-esp32p4-touch-lcd-43c-v10)

[中文](README.md) · [English](README.en.md)

板卡 ID：`waveshare-esp32p4-touch-lcd-43c-v10`。以下以 3.0 正式版 [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 为例，请勿混用正式版下载页的其他版本。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin) | 8,850,816 | `eab5147e908c87ad597f9343b768fd346ce508b12a82be1a72ce5a8728e84f2d` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 网页烧录

用 USB 数据线连接标有 **USB TO UART** 的 Type-C 接口。关闭占用该串口的日志终端。

先备份，按 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 中 `v3.0.0_SHA256SUMS.txt` 的 SHA-256 核验文件。校验不符就停止。整片包用 esptool 或下方网页工具的本地 BIN 模式从 `0x0` 写入，会覆盖 NVS（非易失存储）。写完需要重新配网和绑定。

1. 用电脑上的 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)。在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备**，在浏览器弹窗中选择本板串口。若连接失败，按住 BOOT，按一下 RESET，再松开 BOOT。确认识别到 ESP32-P4。如果显示 ESP32-C6，请检查接线。
2. 选择 **本地 BIN**，打开正式版完整镜像 `v3.0.0_waveshare-esp32p4-touch-lcd-43c-v10_merged.bin`。
3. 确认完整镜像起始地址为 `0x0`，点击 **开始烧录**。写入期间保持 USB 连接，在 **烧录过程** 中查看结果。
4. 打开 **串口日志**（115200 波特）。首启先运行 `factory` 槽的 `xiaotai_c6_factory_updater`，再自动重启进入 `ota_0` 的 `xiaotai_app`。**更新期间切勿断电、拔线或按复位键。**

![小钛网页烧录工具中已选中微雪开发板 · ESP32-P4（4.3寸屏）](../../images/flashing/xiaotai-waveshare-esp32p4-touch-lcd-43c-v10.png)

接口与下载模式详见[板卡官方说明](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/)。

烧录前校验，使用发布说明中的 BIN SHA-256；Windows 用 `Get-FileHash -Algorithm SHA256 "实际BIN路径"`，
Linux 用 `sha256sum "实际BIN路径"`，macOS 用 `shasum -a 256 "实际BIN路径"`。

## 首次使用

> **首启请等待，切勿断电。** 完整包从 `0x0` 写入后，P4 会先核对板载 C6 固件，必要时更新。此时主界面和 AT 控制台可能尚未就绪。等 `xiaotai_app` 启动后再配网，先发 `AT+HELP`，再用可用的 `AT+VERSION` 核对板卡 ID 和 `3.0.0`，不能只看共享工程名。

### 1. 配置 Wi-Fi

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

首次烧录、清除过 Wi-Fi 或已保存网络连接失败时，屏幕显示配网引导，并广播无密码的
`XiaoTai-XXXX` 热点。用手机连接该热点；提示“无互联网”属于正常现象。配网页没有
自动打开时，访问 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi，输入路由器密码并提交。
热点重新出现表示联网失败，需要检查密码、信号覆盖和 ESP-Hosted（P4 与 C6 的联网方案）。


### 2. 绑定设备

需要绑定时，屏幕显示 6 位验证码和二维码。让手机恢复互联网连接，扫描二维码或打开
[小钛设备页](https://xiaotai.chat/devices)，在添加设备处输入验证码。验证码过期时使用
屏幕刷新后的号码。设备进入首页/在线状态后，才表示绑定成功。

### 3. 验证与恢复

先尝试 AI 对话，再从网页打开实时查看和双向对讲。有联系人后可体验设备呼叫或
微信通话。结束会话后应回到首页；开发验收项目见“测试”一节。

配网页打不开时确认手机仍连接设备热点；绑定页没有验证码时检查 IP 地址、系统时间和
服务发现。需要更换网络或重新绑定时，进入“设备设置 → 重置设备”，确认后重新配网并
绑定。不要擦除整片 Flash。

## 规格

| 项目 | 内容 |
| --- | --- |
| 板卡 ID（仓库中的开发板唯一名称） | `waveshare-esp32p4-touch-lcd-43c-v10` |
| 芯片与平台 | ESP32-P4 / ESP-IDF 6.1.1 |
| 存储 | 32 MB Flash、32 MB PSRAM |
| 显示与触摸 | 4.3 英寸 800×480 横屏产品布局，ST7701 DSI、GT911 |
| 音频 | ES7210 采集、ES8311 播放，支持 AEC |
| 摄像头 | OV5647 MIPI-CSI |
| 网络 | ESP32-C6 + ESP-Hosted/SDIO |
| 产品能力 | H5、AI、设备呼叫、微信 VoIP、屏幕与触摸交互 |

实物以完整型号、商品编号 33875 和 PCB（印刷电路板）V1.0 丝印为准。
本板只能使用与 `waveshare-esp32p4-touch-lcd-43c-v10` 对应的配置和固件包。

### 固件配置与布局

3.0 共享工程的完整烧录见[从源码编译后烧录](#从源码编译后烧录)。[单板验证包](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包)只含应用、符号和说明文件，不含出厂更新器。

### 屏幕布局与字体约束

3.0 的 [companion 产品](../../../products/companion/product.json)按显示面匹配主题。本板 **800×480 横屏使用 `lcd480`**，主题名不是屏幕宽度。更换屏幕后需重新验证字号、换行和触摸区域。

## 音视频参数

ES7210 采集，ES8311 播放。3.0 默认网络音频为 G.711 A 律（`alaw`），8 kHz 单声道。AI 默认双向使用此格式，请求写 `g711a`，响应兼容 `alaw`。

### 历史记录

OV5647 的安装方向与屏幕方向分开。rc.4 的摄像头清单为 `rotation=3`，后续 3.0 源码改为 `rotation=1`。核对时记录实际版本并在接收端检查方向、帧率和码率。800×480 是屏幕尺寸。

## 环境与依赖

| 依赖项 | 固定版本或文件 | 来源或下载链接 | SHA-256 |
| --- | --- | --- | --- |
| 主机环境 | Linux/WSL2、Git、Python 3 | [Git](https://git-scm.com/downloads)、[Python](https://www.python.org/downloads/) | 无 |
| ESP-IDF | `v6.1.1`，提交 `051e4c4eb20346e043cdd47bc388fde75ff8af63` | [Espressif 官方仓库](https://github.com/espressif/esp-idf/tree/051e4c4eb20346e043cdd47bc388fde75ff8af63) | 无 |
| C/C++ 编译器 | `riscv32-esp-elf-gcc 15.2.0`，构建标识 `esp-15.2.0_20251204` | [ESP-IDF 工具清单](https://github.com/espressif/esp-idf/blob/051e4c4eb20346e043cdd47bc388fde75ff8af63/tools/tools.json) | 无，安装器按工具清单校验下载文件 |
| TiRTC（3.0） | 2.6.3，`lib/libTiRTC.a` | [官方来源清单](../../../net/rtc/sources.json) 的 `esp32p4-idf6.1` | `b2340c660f902667acebda28b0f9216f7ae4482ca7f1d8019b14e8b6bbd2fff5` |
| ESP-IDF 组件（3.0） | `esp_wifi_remote` 1.6.5、`esp_hosted` 3.0.7 | [P4 依赖](../../../firmware/esp-idf/common/chips/esp32p4/main/idf_component.yml) | [锁定文件](../../../firmware/esp-idf/common/chips/esp32p4/dependencies.lock) |

[板卡清单](../../../boards/waveshare/esp32p4-touch-lcd-43c/board.json)指定 ESP-Hosted 协议 3.0.7。C6 从机工程为 `xiaotai_c6_cp`，与 P4 上的出厂更新器不是同一工程。

排查误用旧库：若 `libTiRTC.a` 的 SHA-256 为 `6e3f319e83681be976d3bbb626f3a394878b6161af3a99be8a54f2011059523d`，
这是旧工程的 rev < 3 库，不是上表的 3.0 依赖。请按源码构建步骤重新拉取。

## 原理图与硬件资料

| 资料名称 | 版本或标识 | 链接 | SHA-256 | 资料状态 |
| --- | --- | --- | --- | --- |
| 微雪官方产品文档 | SKU 33874/33875 | [在线文档](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/) | 无 | 已提供 |
| 官方相关资料页 | 无 | [在线文档](https://docs.waveshare.net/ESP32-P4-WIFI6-Touch-LCD-4.3/Resources-And-Documents/) | 无 | 已提供 |
| ESP32-P4-WIFI6-Touch-LCD-4.3 原理图 | 实物 PCB V1.0 | [PDF](https://www.waveshare.net/w/upload/b/b8/ESP32-P4-WIFI6-Touch-LCD-4.3-schematic.pdf) | `3697baa3ded0089446baf09705f437d13cf0324874031ccc57fd9b72cd9dfe53` | 已提供 |
| 微雪官方参考仓库 | 核对提交 `74d1a81` | [GitHub](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-4.3)、[Gitee](https://gitee.com/waveshare/esp32-p4-wifi6-touch-lcd-4.3) | 无 | 已提供 |

原理图对应实物版本、BSP 版本和实测差异记录在工程 Hardware IR（硬件信息记录）中。

## 开发

### 目录结构

从仓库根目录看，这块板相关的代码分布如下：

```text
xiaotai/
├── boards/waveshare/esp32p4-touch-lcd-43c/ # 声明式板卡清单（board.json）与硬件接线事实
├── products/companion/                     # 产品能力、交互与布局配置（product.json）
├── app/、core/、common/、net/              # 跨芯片界面、业务、框架与网络服务
├── hal/、port/                             # 逻辑外设、跨芯片驱动（ST7701/GT911/ES7210/ES8311）与芯片接口
└── firmware/esp-idf/app/                   # ESP-IDF 共享启动工程与 factory-dual-ota 烧录规则
```

构建产物由 `tools/build.py`（底层调用 `tools/build_3_0.py`）隔离生成在 `--out` 指定的外部目录中，
不污染源码树。采集、编解码和显示的历史诊断数据记在[媒体诊断记录](../../development/MEDIA_PIPELINE_DIAGNOSTICS.md)。

引脚、外设及证据等级见 [`hardware-ir.json`](hardware-ir.json)。云服务装配见 `core/cloud`，实时会话见 `core/live`。

### 按任务查找代码

| 要修改的内容 | 首先查看 | 边界说明 |
| --- | --- | --- |
| 板卡型号、引脚、分区布局与按键声明 | `boards/waveshare/esp32p4-touch-lcd-43c/board.json` | 只放该 PCB 和外设组合特有的硬件事实 |
| 共享构建与板表代码生成 | `tools/build.py`、`tools/build_3_0.py`、`tools/generate_3_0_config.py` | 校验清单并生成板表与 SDK 默认配置 |
| H5、AI、设备呼叫和微信 VoIP 业务状态 | `core/`、`common/` | 纯 C 状态机与资源仲裁，不含芯片或器件名 |
| 屏幕显示、触摸、音频、摄像头与 Hosted 驱动 | `hal/drivers/`、`port/esp-idf/` | ST7701、GT911、ES8311/ES7210、OV5647 CSI 与 C6 SDIO |
| 共享固件入口与 `factory-dual-ota` 烧录规则 | `firmware/esp-idf/app/` | 保持 `ota_0 (0x200000)` 写入与 `factory (0x10000)` 保护 |
| 回归测试和构建约束 | `tests/`、`tools/tests/` | 修改行为时先补失败用例，再改实现 |

### 推荐修改顺序

1. 先读根目录 [`AGENTS.md`](../../../AGENTS.md)、[`ARCHITECTURE.md`](../../../ARCHITECTURE.md)
   和[测试说明](../../../tests/README.md)，确认改动属于产品、业务、驱动还是板级清单。
2. 调整板级硬件接线时修改 `boards/waveshare/esp32p4-touch-lcd-43c/board.json`，并运行 `python3 tools/build.py --validate` 核对约束。
3. 先补齐主机回归测试，再修改实现或重新编译目标固件。
4. 运行本页“测试”中的命令，最后上板验证双向媒体、会话互斥和资源释放。

## 编译

```bash
bash tools/setup_esp_idf.sh esp32p4
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10 --out <构建输出目录>
```

共享工程入口为 `firmware/esp-idf/app/`。如需附带出厂 ESP32-C6 更新器镜像，追加
`--factory-updater <c6-updater.img 路径>`，并在生成目录确认 `flash_args` 将应用写入 `0x200000`。

### 其他烧录方式

#### 从源码编译后烧录

按[源码获取说明](../../../README.md#从源码编译)准备仓库，并安装本板要求的 ESP-IDF。
在仓库根目录先拉取官方 TiRTC 预编译库（写入本地被忽略的 `tirtc-sdk/esp32p4-idf6.1`，构建时自动探测并启用 `CONFIG_FREERTOS_HZ=1000`；如需指定其他目录可追加 `--tirtc-dir <路径>`），再执行构建与烧录：

以下按源码清单分文件写入。先核对生成的 `flasher_args.json`，确认引导程序、分区表和启动记录可以更新后再执行最后一行。它不是单应用升级。

```bash
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10 --out <构建输出目录>
idf.py -C <构建输出目录>/project -B <构建输出目录>/build -p <串口> flash monitor
```

3.0 使用 `factory-dual-ota`：主应用 `xiaotai_app.bin` 写入 `ota_0`（`0x200000`），`ota_1` 位于 `0x930000`。
开发构建不带更新器时，完整烧录保留 `factory`（`0x10000`），初始化 `otadata` 指向 `ota_0`。
发布构建必须通过 `--factory-updater <c6-updater.img 路径>` 或板目录的 `factory/c6-updater.img` 提供 C6 更新器，完整烧录会将它写入 `factory`。

`<串口>` 换成本机实际端口；`idf.py` 会使用工程烧录清单和正确地址。
普通升级不执行 `erase-flash`。示例命令截图不代表已在当前硬件执行：

![微雪 ESP32-P4-WIFI6-Touch-LCD-4.3 工程编译及烧录命令](../../images/flashing/project-waveshare-esp32p4-touch-lcd-43c-v10.png)

## 测试

```bash
bash tools/check.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10
```

实板验证要覆盖显示与触摸方向、C6 联网、摄像头关键帧、H5、AI、设备呼叫和微信
VoIP。音视频分别记录实际帧率、码率、丢帧、首包、AEC 参考不足和会话释放结果。

## 排查

- 无法联网：用 `AT+NET` 查网络状态，再用 `AT+COMPANION LIVE` 实时读 C6 信息。若读取失败，检查 SDIO 和 ESP-Hosted 初始化日志；能读到 `xiaotai_c6_cp` 但仍掉线时，用 `AT+NET DIAG` 查看连接尝试、地址获取与断线记录。
- OTA 后反复重启：仅待验证镜像才调度 `ota_confirm`。在 `xiaotai_app` 日志中找 `confirmed valid`；若出现 `confirm failed`、`ota confirm task create failed` 或 `requesting rollback`，保留分区名、错误码及之前的启动日志。普通启动没有确认日志不代表失败。
- 视频方向或比例错误：分开记录业务、上下行、采集方向和实际显示方向。
- 单向无声：核对业务类型、音频流编号、订阅状态和首包统计，微信音频固定使用流 0。
- 会话结束后异常：检查旧 generation（会话代次）回调是否被拒绝，以及相机和音频资源是否释放。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

rc.4 已编译，待实板验证。快速接听和挂断有复位风险。复现时保存版本、启动槽、复位原因和脱敏日志，避免连续重试。

TODO：硬件按键映射待不同批次 PCB 复核，以实板为准。
