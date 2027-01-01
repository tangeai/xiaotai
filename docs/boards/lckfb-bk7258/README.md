# 立创·实战派 BK7258

[返回开发板目录](../README.md) · [固件下载与发布说明](../../downloads.md#sha-256)

[中文](README.md) · [English](README.en.md)

`lckfb-bk7258` 使用单块触摸屏和按键。3.0 共享工程与觅感双屏板的接线不同。本文的首次使用与诊断以小钛默认产品为例。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-bk7258_all-app.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_lckfb-bk7258_all-app.bin) | 2,992,000 | `f59e3870a3421a0f43c18ba4e603c856522335684acd0a2c83c98a0c876dc94f` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

安装 3.0 时，从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载 `v3.0.0_lckfb-bk7258_all-app.bin`。对照同页 `v3.0.0_SHA256SUMS.txt` 校验 SHA-256。只选本板文件，校验不符就停止。

**先备份原厂固件及射频（RF）校准数据。** 按下文 BKFIL 步骤从 `0x0` 写入整包，保留校准和工厂数据。不要全片擦除或使用 esptool。通信核（CP）`0x11000` 与应用核（AP）`0x165000` 是包内偏移，不能作为整包起点。

重启后从串口核对板卡 ID 和 `3.0.0`（build 1000）。若握手失败，检查 UART0、数据线和占用端口的程序，再按提示复位。下方网页选项用于 [2.x 正式版](../../downloads.md#lckfb-bk7258)。

### 网页烧录（2.x 归档）

按[立创接线说明](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/burn.html)用 USB 数据线连接开发板。关闭占用该串口的日志终端。

首次烧录前请备份原厂固件和射频校准数据。更新固件时不要全片擦除。

1. 用电脑上的 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)。在 **芯片平台** 选择 **博通集成 Beken（BK7258）**，点击 **连接设备**，在浏览器弹窗中选择本板的 UART0 下载串口。若自动复位后仍连不上，保持串口连接，按一下复位键或给开发板重新上电。
2. 在 **小钛固件** 下选择 **立创实战派开发板 · BK7258**。在 **固件版本** 中选择标有 `xiaotai`、版本号与下载页一致的条目。
   已下载[发布镜像](../../downloads.md#lckfb-bk7258)时，切换到 **本地 BIN**，打开 `v2.1.3_lckfb-bk7258_all-app.bin`。
3. 确认完整镜像起始地址为 `0x0`，点击 **开始烧录**。写入期间保持供电和 USB 连接，等待 **烧录过程** 显示完成。
4. 设备重启后，打开 **串口日志**，波特率设为 115200。确认板卡 ID 为 `lckfb-bk7258`，再将日志中的固件版本与发布说明里的内嵌版本对照。

![小钛网页烧录工具中已选中立创实战派开发板 · BK7258](../../images/flashing/xiaotai-lckfb-bk7258.png)

### v3.0.0 桌面工具 BKFIL

下载并安装 Beken 官方烧录工具 **BKFIL v4**，按电脑系统选择：

| 系统 | 官方下载目录 |
|---|---|
| Windows | [下载 Windows 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/windows/) |
| macOS | [下载 macOS 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/macos/) |
| Linux | [下载 Linux 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/linux/) |

打开对应目录，下载适合电脑系统的安装包。界面与参数说明见
[BKFIL v4 官方操作指南](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/index.html)；
本板接线、复位和下载握手方式见
[立创官方烧录教程](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/burn.html)。

### BKFIL 烧录步骤

1. 选择上面的v3.0.0 整包或对应的 2.x 归档整包，核对板卡 ID 和 SHA-256。
2. 按立创官方烧录教程连接电脑，关闭占用串口的日志终端。打开 BKFIL，点击 **Select Port**，选择本板串口。
3. 点击 **Select BIN**，选择 **`v3.0.0_lckfb-bk7258_all-app.bin`**，确认 **Start Address** 为 **`0x00000000`**，勾选该文件。
4. 点击 **Download**，按工具提示复位或重新上电。等待写入和工具校验完成，再重新上电。
5. 打开 115200 波特率串口日志，核对板卡 `lckfb-bk7258` 和发布说明列出的内嵌版本，再进行配网与绑定。

下面使用 BKFIL 官方指南的界面截图，红框标出了操作位置。截图中的串口号、文件路径和
波特率是示例；串口选电脑实际识别的设备，固件选上面的立创 BIN 文件。
`Baud` 是烧录速率，`AppResetBaud` 是应用复位通信速率，两者不是同一项。

**选择串口。** 点击 **Select Port**，选择本板串口，再点击 **OK**。

![BKFIL 选择串口和波特率，红框标出设置位置](../../images/flashing/bkfil-select-port.png)

**选择固件。** 点击 **Select BIN**，选择 `v3.0.0_lckfb-bk7258_all-app.bin`。

![BKFIL 选择固件，红框标出 Select BIN 按钮](../../images/flashing/bkfil-select-bin.png)

**确认地址并下载。** 文件起始地址为 **`0x0`**，勾选文件后点击 **Download**。

![BKFIL 开始烧录，红框标出 Download 按钮，文件行显示起始地址 0x0](../../images/flashing/bkfil-download.png)

| 文件 | 用途 |
|---|---|
| `v3.0.0_lckfb-bk7258_all-app.bin` | **直接用于串口烧录**，起始地址 **`0x0`** |

如需核验文件，使用发布说明中的 BIN SHA-256 校验值。
首次烧录前请备份原厂固件和射频校准资料；日常更新保留校准、工厂数据和凭证分区，
不要全片擦除。自行编译时，使用“编译”一节列出的 `out/all-app.bin`，地址同样为 `0x0`。

## 首次使用

确认 `all-app.bin` 已经完整烧录且设备正常重启，再进行下面的配网和绑定。

### 1. 配置 Wi-Fi

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

没有保存的网络或连接失败且进入配网模式时，按屏幕提示查找
无密码的 `XiaoTai-XXXX` 热点。用手机或电脑连接该热点；提示“无互联网”属于正常现象。
配网页没有自动打开时，访问 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi，输入路由器密码
并提交。热点重新出现表示联网失败，需要检查密码和信号覆盖。

### 2. 绑定设备

手机恢复互联网连接，打开[小钛设备页](https://xiaotai.chat/devices)。按提示扫码或在添加设备时输入完整六位绑定码，保留前导零。过期请用新码。核对平台显示绑定成功且设备上线。

### 3. 验证与恢复

先检查设备能否回到首页。点击电话时，无联系人且启用微信则进入授权指引，只有一人时打开详情，多人时打开通讯录。选择可用的通话方式并在结束后确认恢复空闲。

联网失败时先按[排查](#排查)查询状态，再按配网页提示重试。不要用清除绑定来排查无线信号。

## 规格

| 项目 | 内容 |
| --- | --- |
| 板卡 ID（仓库中的开发板唯一名称） | `lckfb-bk7258` |
| 芯片与平台 | BK7258 / BK-AVDK SMP 3.1.1.10（固定 SDK 配置；实测范围见文末） |
| 存储与内存 | 8 MiB Flash、16 MiB PSRAM、640 KiB SRAM（均为当前分区/内存配置声明） |
| 显示与触摸 | ST7789V2 SPI 屏、FT6336 触摸 |
| 音频 | 板载模数与数模转换器、麦克风、扬声器和功放 |
| 摄像头 | DVP 并行摄像头，清单列出 GC0308、GC2145 |
| 网络 | 2.4 GHz Wi-Fi |
| 产品能力 | H5 实时查看/双向对讲、AI 对讲、设备呼叫、微信 VoIP |

可辨认 PCB（印刷电路板）版本的照片仍需归档。当前身份要结合实物丝印与启动探针报告核对。
上述 Flash、PSRAM 和 SRAM 容量来自当前 BK7258 工程的分区与内存区域配置；其中 AP
启动日志显示约 10.6 MiB 的动态 PSRAM 堆，这是分配给 AP 的可用区域，不是物理 PSRAM
总容量。当前 AP 探针不能读取 Flash JEDEC ID，因此 8 MiB Flash 尚未获得运行时器件识别
结果，不能表述为实测容量。

## 音视频参数

3.0 默认网络音频是 G.711 A 律（PCMA，`alaw`），8 kHz 单声道。AI 对话默认双向使用这一格式，请求写 `g711a`，也接受响应中的 `alaw`。本地 16 kHz 采样不能直接当作网络采样率。

核对网页实时查看、设备呼叫和微信通话时，分别记录协商的编解码器、收发计数和实听结果。按实装 GC0308 或 GC2145 检查 H.264 首帧、帧率、丢帧和方向。当前源码清单声明 `rotation=1`，以实物回归为准。

## 环境与依赖

仅烧录发布固件不需要搭建开发环境。从源码编译时，准备以下工具和依赖。

| 依赖项 | 固定版本或文件 | 来源或下载链接 | SHA-256 |
| --- | --- | --- | --- |
| 主机环境 | Linux/WSL2、Git、Python 3 | [Git](https://git-scm.com/downloads)、[Python](https://www.python.org/downloads/) | 无 |
| BK-AVDK SMP | `release/v3.1.1.10`，提交 `398cab28b938e69ba2071a597daf00845dd080b6` | [Beken 官方发布](https://github.com/bekencorp/bk_avdk_smp/releases/tag/release%2Fv3.1.1.10) | 无 |
| C/C++ 编译器 | `arm-none-eabi-gcc 10.3.1 20210824`，`gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2` | [Beken 官方 Arm 工具链目录](https://dl.bekencorp.com/tools/toolchain/arm) | `97dbb4f019ad1650b732faffcc881689cedc14e2b7ee863d390e0a41ef16c9a3` |
| TiRTC-Nano | 本地交付的 `tirtc__beken-bk7258__gcc-arm-none-eabi-10.3-2021.10__v2.6.3__mini`，manifest 指向 BK-AVDK 3.1.1.10 | 公开下载链接待核实 | 工程内静态库：`77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478` |
| 厂商组件 | AP/CP 多媒体、网络、显示、触摸、DVP（数字视频端口）和音频组件 | [BK-AVDK SMP 源码](https://github.com/bekencorp/bk_avdk_smp/tree/398cab28b938e69ba2071a597daf00845dd080b6) | 无 |

本工程使用独立的 AP/CP 配置、分区、TLS（安全传输）库和 TiRTC 静态库，
编译器与库的二进制接口需要匹配。

第一次开发 BK7258 时，先按[立创官方环境搭建](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/programming-environment-setup.html)
准备主机，再阅读 [AP/CP 双镜像架构](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/advanced-guide/ap-cp-architecture.html)。

需要查阅编译选项和平台接口时，使用 [Beken BK7258 SDK 文档](https://docs.bekencorp.com/arminodoc/bk_avdk_smp/smp_doc/bk7258/en/v3.1.1/index.html)。

## 原理图与硬件资料

| 资料名称 | 版本或标识 | 链接 | SHA-256 | 资料状态 |
| --- | --- | --- | --- | --- |
| BK7258 SMP 官方文档 | v3.1.1 | [在线文档](https://docs.bekencorp.com/arminodoc/bk_avdk_smp/smp_doc/bk7258/en/v3.1.1/index.html) | 无 | 已提供 |
| BK7258 Datasheet | 无 | [PDF](https://docs.bekencorp.com/spec/BK7258/BK7258%C2%A0Datasheet.pdf) | 无 | 已提供 |
| BK7258 官方硬件资料索引 | v3.1.1 | [在线文档](https://docs.bekencorp.com/arminodoc/bk_ai_smp/bk7258/en/v3.1.1/hw-reference/index.html) | 无 | 已提供 |
| 立创·实战派 BK7258 官方环境教程 | 无 | [在线教程](https://wiki.lckfb.com/zh-hans/szpi-bk7258/szpi-bk7258/basic/programming-environment-setup.html) | 无 | 已提供；不代替原理图 |

引脚和外设结论以工程 Hardware IR（硬件信息记录）及实板验证为准。

## 开发目录

修改源码前，需要熟悉 C 语言、Git 和串口日志。BK7258 工程分别构建 AP（应用核）与
CP（通信核）镜像，再打包为完整烧录文件；入口和配置见下表。

### 目录结构

```text
xiaotai/
├── boards/lckfb/bk7258/                       立创 v2 板清单与说明
├── products/companion/product.json            产品能力与交互清单
├── hal/beken/、hal/drivers/                   BK7258 外设抽象与复用驱动（ST7789/FT6336）
├── port/beken/、net/beken/                    BK7258 芯片移植、网络与 TiRTC 适配
├── firmware/beken/app/                        BK7258 3.0 AP/CP 共享原厂工程
│   ├── main/                                  最小 AP 启动入口（xiaotai_app_start）
│   ├── ap/、cp/                               共享 AP/CP 配置与启动入口
│   ├── partitions/                            8 MiB Flash 分区与内存布局
│   └── tools/                                 共享构建入口 build.sh 与 Kconfig 渲染
└── docs/boards/lckfb-bk7258/                  硬件探针报告、原理图参考与验收记录
```

`build/`、`output/` 和 `tools/__pycache__/` 是生成目录，不是源码入口。不要直接修改其中
的文件，也不要让源码引用这些目录。

### 按任务查找代码

| 要修改的内容 | 首先查看 | 说明 |
| --- | --- | --- |
| 开发板型号、构建入口和能力声明 | [`boards/lckfb/bk7258/board.json`](../../../boards/lckfb/bk7258/board.json) | v2 声明式板清单，对接 `firmware/beken/app/` |
| GPIO、电源、按键、触摸、显示、摄像头和音频接线 | [`boards/lckfb/bk7258/board.json`](../../../boards/lckfb/bk7258/board.json)、[`BK7258_SCHEMATIC_REFERENCE.md`](BK7258_SCHEMATIC_REFERENCE.md) | 引脚与外设参数由 `board.json` 声明并生成板表 |
| AP/CP 启动顺序或组件装配 | [`main/main.c`](../../../firmware/beken/app/main/main.c)、[`cp/cp_main.c`](../../../firmware/beken/app/cp/cp_main.c)、[`ap/CMakeLists.txt`](../../../firmware/beken/app/ap/CMakeLists.txt) | CP 负责平台启动，AP 经 `xiaotai_app_start()` 启动 |
| 通话、房间和 AI 会话 | [`core/live/`](../../../core/live/)、[`common/framework/`](../../../common/framework/) | 会话状态机使用框架资源租约 |
| 云端装配、登录和绑定 | [`core/cloud/`](../../../core/cloud/)、[`net/api/`](../../../net/api/) | `core/desk` 仍提供样例和辅助逻辑 |
| 配网热点和 `192.168.6.1` 页面 | [`net/beken/`](../../../net/beken/)、[`net/web/setup.html`](../../../net/web/setup.html) | 管理 STA、SoftAP 配网热点与 3.0 共享配网页面 |
| 设备绑定、服务发现、HTTP 和 MQTT | [`net/discovery/`](../../../net/discovery/)、[`net/signaling/`](../../../net/signaling/)、[`core/cloud/`](../../../core/cloud/) | 负责云服务接口与消息通道，不持有媒体设备资源 |
| TiRTC 连接、流编号、回调和异常恢复 | [`net/rtc/tirtc/`](../../../net/rtc/tirtc/) | 全仓仅本目录允许包含 TiRTC 头文件，只负责传输、不做媒体处理 |
| 麦克风、扬声器、编解码和 AEC | [`hal/beken/`](../../../hal/beken/)、[`core/media/`](../../../core/media/) | 媒体流复用 3.0 公共管线，音频与功放引脚由板表声明 |
| 摄像头采集、H.264 和视频发送 | [`hal/beken/`](../../../hal/beken/)、[`CAMERA_HARDWARE_CHECKLIST.md`](CAMERA_HARDWARE_CHECKLIST.md) | DVP/H.264 由共享工程适配 |
| 屏幕页面、触摸区域和按键意图 | [`app/`](../../../app/)、[`hal/drivers/`](../../../hal/drivers/) | 复用 ST7789 与 FT6336 控制面驱动，业务状态由 `core/` 管理 |
| 持久化、串口命令、运行指标和硬件探针 | [`port/beken/`](../../../port/beken/)、[`probe-report.hardware.json`](probe-report.hardware.json) | EasyFlash/总线上移至 `port/beken/`，实测证据归档在本目录 |
| 分区、编译环境和打包 | [`partitions/`](../../../firmware/beken/app/partitions/)、[`tools/`](../../../firmware/beken/app/tools/) | 修改后同时验证 AP、CP、整包和 Flash 布局 |

### 屏幕布局与字体约束

本板当前屏幕适配为 **320×240 横屏**，variant 选择 **`compact`** 布局，产品正文、
按钮、设置值、联系人与动态字幕统一使用 **16 像素**字库。每个固件只链接所选字号，
不允许缺字后回退到另一字号。字号由 `product/interaction/profiles.json` 的
`font_size_px` 约束，不按芯片类型自行推断。

更换屏幕时必须重新登记分辨率、方向与布局，并验证字号、换行和触摸区域。当前屏幕
硬件证据仍以本板 Hardware IR / 探针资料为准；布局配置不能替代硬件证据。完整要求见
[产品交互规范 §1.3](../../product/PRODUCT_INTERACTION_PROFILES.md#13-屏幕布局与字库约束)。

### 推荐修改顺序

1. 先判断改动属于产品规则、BK 平台适配还是当前开发板硬件，避免在错误层级修补。
2. 修改业务行为前，从对应 `core/`、`hal/` 或 `tools/tests/` 主机单测补充先失败的回归用例，再改实现。
3. 修改引脚、总线、DMA、时钟、电源或器件初始化时，只改板级/平台代码，并核对
   `probe-report.hardware.json` 和实板测量结果。
4. 修改界面、按钮或用户流程前，阅读
   [`PRODUCT_INTERACTION_PROFILES.md`](../../product/PRODUCT_INTERACTION_PROFILES.md)；修改房间
   分配触发条件时，以其中的“房间分配刷新”一节为准。
5. 完成后运行本页“测试”一节中的检查和构建命令；涉及外设或媒体时，还要执行对应实板
   验证，不能只看编译结果。

共享工程说明见 [`firmware/beken/app/README.md`](../../../firmware/beken/app/README.md)，
根目录 [`ARCHITECTURE.md`](../../../ARCHITECTURE.md) 说明整体分层，
[测试说明](../../../tests/README.md)说明测试要求。

## 编译

先按[共享工程说明](../../../firmware/beken/app/README.md)准备工具链、Python 环境和原厂 SDK。从仓库根目录运行下面的命令，先用 `--dry-run` 核对目标。

```bash
python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json --dry-run
python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json
```

整包产物位于
`firmware/beken/app/build/lckfb-bk7258/companion/default/out/all-app.bin`，
同时保留 `ap.elf` 和 `cp.elf`。`ap.bin`、`cp.bin` 与 `app_pack.rbl` 仅在原厂工程生成时复制，不能代替整包。
构建前由 `tools/generate_3_0_config.py` 按 `board.json` 与 `product.json` 自动生成板表与配置。

3.0 版本号来自仓库根 `VERSION`，2.x 回归对照基线保留为 `2.1.6 / 127`（见 ADR 0003）。
版本、打包和发布要求见[固件版本与发布](../../../CONTRIBUTING.md#固件版本与发布)。

## 测试

```bash
bash tools/check.sh
python3 tools/build.py --board lckfb-bk7258
```

上板后检查显示、触摸、摄像头、AI、网页对讲及微信通话。核对 8 kHz 单声道音频和回声消除效果。结束后确认设备恢复空闲，任务与内存回收且没有重启。

## 排查

3.0 控制台启用时，在 115200 波特率的 CP 串口先发第一行。`ap_cmd` 把输入交给 AP，`xt` 转发给小钛，也可写 `ap_cmd xiaotai AT+HELP`。只有帮助中列出的查询才能继续。

```text
ap_cmd xt AT+HELP
ap_cmd xt AT+VERSION
ap_cmd xt AT+NET
ap_cmd xt AT+CALL
```

若只看到 CP 帮助，检查两层前缀。缺少命令时核对镜像和构建选项。3.0 没有 `ota-check`、`ota-status` 别名。详见[串口手册](../../development/SERIAL_COMMANDS.md)。

- H5 下行无声：检查流 14 是否收到数据、A-law 解码是否产出 PCM、DAC 写入和功放 GPIO。
- 微信上行无声：检查流 0 的平台接受状态；持续 `rc=-40006` 表示上行尚未就绪。
- 视频连接中断：记录 TiRTC 缓冲占用、实际码率、关键帧和丢帧，不只看 Wi-Fi RSSI。
- AI 异常或自打断时，检查协商的 8 kHz 音频、回声消除参考和上次会话的退出顺序。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

H5 实时查看/双向对讲、AI 对讲和微信 VoIP 已有历史实板使用记录，结论仅适用于对应固件及已测项目。
历史镜像身份与实测边界见[验证记录](VALIDATION.md)。

TODO：补齐新镜像的逐项验收、长稳时长、Flash JEDEC 识别、PCB 版本和板卡照片；
OTA、弱网恢复、双讲 AEC 与多人对讲长测仍需专项验证。

含凭证的原始日志和按日期记录的稳定性调查不进入源码仓库；当前验证结论应写入与
固件 SHA-256 绑定的 HIL 记录。

### 串口配置时间服务器

以下时间服务器和在线升级说明仅供 **2.x 旧工程** 查阅，先在旧固件帮助中确认可用。

`ap_cmd ntp-show` 查看已保存的主 NTP 服务器覆盖项（无有效覆盖项时显示默认值，并提示可能未保存、读取失败或损坏）。
使用 `ap_cmd ntp-set time.example.com` 或 `ap_cmd ntp-set 192.168.1.10` 保存；
`ap_cmd ntp-reset` 恢复默认。保存或恢复成功后设备会重启，中断正在进行的通话；
保存失败不重启。

支持最长 253 字符的 DNS 主机名或 IPv4 地址，不支持 URL、端口、路径、空格或 IPv6；
NTP 使用 UDP/123。原有备用服务器保留，因此这是主服务器优先配置，不是唯一时间源。
恢复出厂设置会清除覆盖项。重启后先确认校时成功，再测试通话。

NTP IPv4 地址使用不带前导零的十进制格式，例如 `10.0.0.1`；`010.0.0.1` 会被拒绝。

### 2.0.0 在线升级

首次通过 USB 烧录 2.0.0 整包以启用暂存分区。此后在线升级使用本板专用 OTA 文件。安装失败且无法启动时，通过 USB 重刷整包恢复。

### 历史记录

rc.4 当时待实板验证。
