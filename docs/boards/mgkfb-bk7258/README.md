# 觅感 AI 玩具开发板 BK7258

[返回开发板目录](../README.md) · [固件下载与发布说明](../../downloads.md#mgkfb-bk7258)

[中文](README.md) · [English](README.en.md)

`mgkfb-bk7258` 是 8 MiB Flash 双圆屏板，靠实体键操作，无触摸。3.0 的小钛产品按构建能力启用设备呼叫、微信、房间和网页实时查看。旧版的功能限制仅适用于相应固件。接听和连续挂断风险见[验证状态与已知限制](#验证状态与已知限制)。

## 烧录

测试 3.0 时，从 [rc.4 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 下载 `v3.0.0-rc.4_mgkfb-bk7258_all-app.bin`。对照同页 `v3.0.0-rc.4_SHA256SUMS.txt` 校验 SHA-256。只选本板文件，校验不符就停止。

**先备份原厂固件及射频（RF）校准数据。** 按下文 BKFIL 步骤从 `0x0` 写入整包，保留校准和工厂数据。不要全片擦除或使用 esptool。通信核（CP）`0x11000` 与应用核（AP）`0x165000` 是包内偏移，不能作为整包起点。

重启后从串口核对板卡 ID 和 `3.0.0-rc.4`（build 4）。若握手失败，检查 UART0、数据线和占用端口的程序，再按提示复位。下方网页选项用于 [2.x 正式版](../../downloads.md#mgkfb-bk7258)。

### 网页烧录

用 USB 数据线连接开发板的通讯 Type-C 接口。关闭占用该串口的日志终端。

首次烧录前请备份原厂固件和射频校准数据。更新固件时不要全片擦除。

1. 用电脑上的 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)。在 **芯片平台** 选择 **博通集成 Beken（BK7258）**，点击 **连接设备**，在浏览器弹窗中选择本板的 UART0 下载串口。若自动复位后仍连不上，保持串口连接，按一下复位键或给开发板重新上电。
2. 在 **小钛固件** 下选择 **觅感 AI 玩具开发板 · BK7258（双屏眼睛）**。在 **固件版本** 中选择标有 `xiaotai`、版本号与下载页一致的条目。
   已下载[发布镜像](../../downloads.md#mgkfb-bk7258)时，切换到 **本地 BIN**，打开 `v<发行版本>_mgkfb-bk7258_all-app.bin`。
3. 确认完整镜像起始地址为 `0x0`，点击 **开始烧录**。写入期间保持供电和 USB 连接，等待 **烧录过程** 显示完成。
4. 设备重启后，打开 **串口日志**，波特率设为 115200。确认板卡 ID 为 `mgkfb-bk7258`，再将日志中的固件版本与发布说明里的内嵌版本对照。

![小钛网页烧录工具中已选中觅感 AI 玩具开发板 · BK7258（双屏眼睛）](../../images/flashing/xiaotai-mgkfb-bk7258.png)

### 备选桌面工具 BKFIL

下载并安装 Beken 官方烧录工具 **BKFIL v4**，按电脑系统选择：

| 系统 | 官方下载目录 |
|---|---|
| Windows | [下载 Windows 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/windows/) |
| macOS | [下载 macOS 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/macos/) |
| Linux | [下载 Linux 版](https://dl.bekencorp.com/tools/bkfil/v4/gui/linux/) |

打开对应目录，下载适合电脑系统的安装包。界面与参数说明见
[BKFIL v4 官方操作指南](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/index.html)。

### BKFIL 烧录步骤

1. 选择上面的候选整包或正式版整包，核对板卡 ID 和 SHA-256。
2. 用本板通讯 Type-C 连接电脑，关闭占用串口的日志终端，打开 BKFIL，点击 **Select Port** 选择对应 COM 口。
3. 选择下载的 **`_all-app.bin`**，起始地址为 **`0x00000000`**。
4. 启动下载，按工具提示复位或重新上电完成下载握手；等待写入及工具校验完成，再重新上电。
5. 打开 115200 波特率日志，核对板卡 `mgkfb-bk7258` 和发布说明列出的内嵌版本，再进行配网与绑定。

下面是 [BKFIL v4 官方操作指南](https://docs.bekencorp.com/arminodoc/bk_app/bkfil_v4/zh_CN/latest/quick_start/quick_start_guide/quick_start_guide.html#id3)中的界面截图，红框标出了操作位置。

**选择串口。** 点击主界面的 **Select Port**，在弹窗中选择本板的串口，再点击 **OK**。
图中的 `COM11` 和波特率是官方示例，COM 口以电脑实际识别的设备为准。
`Baud` 是烧录速率；`AppResetBaud` 是应用复位通信速率，两者不是同一项。

![BKFIL 选择串口和波特率，红框标出设置位置](../../images/flashing/bkfil-select-port.png)

**选择固件。** 点击 **Select BIN**，选择下载的
`v<发行版本>_mgkfb-bk7258_all-app.bin`。

![BKFIL 选择固件，红框标出 Select BIN 按钮](../../images/flashing/bkfil-select-bin.png)

**确认地址并开始烧录。** 文件行中的 **Start Address** 应为 **`0x0`**，
勾选该文件，点击右上角的 **Download**。按工具提示复位或重新上电，等待烧录完成。
图中的路径仅为示例。请使用上一步选择的觅感固件。

![BKFIL 开始烧录，红框标出 Download 按钮，文件行显示起始地址 0x0](../../images/flashing/bkfil-download.png)

| 文件 | 用途 |
|---|---|
| `v<发行版本>_mgkfb-bk7258_all-app.bin` | **直接用于串口烧录**，起始地址 **`0x0`** |

如需核验文件，使用发布说明中的 BIN SHA-256 校验值。

烧录接口使用 UART0（TX GPIO11、RX GPIO10）。
首次烧录前请备份原厂固件和射频校准资料。日常更新使用 **Download** 写入固件，保留数据分区。
**全片擦除会清除本板保存在 Flash 中的 MAC、配网和绑定信息，重新启动后 MAC 可能变化。**
自行编译时，使用“编译”一节列出的 `out/all-app.bin`，地址同样为 `0x0`。

## 首次使用

1. 没有网络配置时，用手机连接设备显示的热点。打开 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi 并提交密码。连不上时检查网络名称、信号和密码再试。
2. 手机恢复互联网连接后打开[小钛设备页](https://xiaotai.chat/devices)，添加设备时输入完整六位绑定码，保留前导零。过期用新码，确认绑定成功且设备在线。
3. 在设备空闲、联系人已同步且对方同意试呼时测试快捷键。若装有摄像头且启用实时查看，再从设备页检查画面。

下图标出了三个按键的位置。以图中方向为准，S1 靠近通讯 Type-C 接口，S2 位于中间，S3 靠近安装孔。

![觅感 BK7258 按键位置：S1 靠近通讯 Type-C 接口，S2 居中，S3 靠近安装孔](images/button-locations.png)

3.0 [默认按键配置](../../../products/companion/product.json)把 S2 作为主键，S1 和 S3 分别对应音量增加和减少。空闲双击 S2 发起语音呼叫。微信呼叫可用时优先平台顺序第一位微信联系人，否则在设备呼叫可用时按顺序查找首个未标离线的设备。

若联系人读取失败，先等同步完成再试。房间内按住主键发言，松开收听。双击没有默认入房动作。旧版 S1 长按配网和 S2 仅呼叫微信的说明只用于对应 2.x 固件。

## 规格

| 项目 | 规格 |
|---|---|
| 开发板 | 觅感 AI 玩具开发板 BK7258 |
| 芯片 | Beken BK7258 |
| 程序 Flash | 8 MiB |
| PSRAM（外部运行内存） | 16 MiB（实板启动堆映射已确认，AP 可用动态堆约 10.6 MiB） |
| 显示 | 两块 GC9D01 SPI 屏，每块分辨率为 160×160 |
| 输入 | S1 GPIO13、S2 GPIO12、S3 GPIO8，低电平有效；无触摸 |
| 音频 | 模拟麦克风；功放 GPIO50，共享外设电源 GPIO52 |
| 摄像头 | 可选 GC2145，DVP（并行视频）接口 |
| 资源存储 | 128 MB SD NAND（规格书标称） |

完整引脚与硬件资料依据见[硬件信息记录](hardware-ir.json)。

## 音视频参数

3.0 默认网络音频是 G.711 A 律（PCMA，`alaw`），8 kHz 单声道。AI 对话默认双向使用这一格式，请求写 `g711a`，也接受响应中的 `alaw`。本地 16 kHz 采样不能直接当作网络采样率。

核对网页实时查看、设备呼叫和微信通话时，分别记录协商的编解码器、收发计数和实听结果。选装 GC2145 时再测 H.264 画面。双屏状态提示不能证明手机已收到画面。

## 环境与依赖

仅烧录发布固件不需要搭建开发环境。从源码编译时，准备以下工具和依赖。

- Beken AVDK SMP `release/v3.1.1.10`，提交 `398cab28b938e69ba2071a597daf00845dd080b6`；[官方 SDK 源码](https://github.com/bekencorp/bk_avdk_smp/tree/release/v3.1.1.10)。
- 编译主机：Linux 或 WSL2，安装 Git、Python 3、CMake 和 Ninja。
- ARM GCC `10.3-2021.10`；[官方工具链下载目录](https://dl.bekencorp.com/tools/toolchain/arm/)，选择 `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2`。
- TiRTC 库位于 `platforms/beken/third_party/tirtc`；编译器与库的二进制接口要求见[来源说明](../lckfb-bk7258/SOURCE_PROVENANCE.md)。

构建脚本默认从仓库的 `.tools/bk_avdk_smp-release-v3.1.1.10` 读取 SDK，
从 `.tools/gcc-arm-none-eabi-10.3-2021.10/bin` 读取编译器。安装在其他位置时，
通过 `SDK_DIR` 和 `XIAOTAI_TOOLCHAIN_DIR` 指定对应路径。

## 原理图与硬件资料

开发板介绍、规格书等 PDF 资料见[觅感官方产品页面](https://www.moresense-tech.com/product/2112502712851202050.html)。
本工程参考《AI 玩具开发板规格书 V1.0》。
规格书校验值、接线依据与待核实项目见[硬件信息记录](hardware-ir.json)。
Beken 参考资料见[官方硬件资料](https://docs.bekencorp.com/arminodoc/bk_aidk/bk7258/zh_CN/v2.0.1/hw-reference/index.html)。

## 开发目录

| 目录 | 用途 |
|---|---|
| `boards/mgkfb/bk7258/` | v2 声明式板清单（`board.json`）与板级说明 |
| `products/companion/product.json` | 产品能力与交互清单 |
| `hal/beken/`、`hal/drivers/` | BK7258 外设抽象、双圆眼跨屏拆分与复用驱动 |
| `port/beken/`、`net/beken/`、`net/rtc/tirtc/` | 芯片接口、网络与实时传输 |
| `core/live/`、`core/cloud/` | 实时会话、云服务装配及绑定 |
| `firmware/beken/app/` | BK7258 3.0 AP/CP 共享原厂工程、分区与构建入口 |
| `docs/boards/mgkfb-bk7258/` | 硬件信息记录、适配说明与验证记录 |

## 编译

在仓库根目录执行：

```bash
python3 tools/build.py --validate
python3 tools/build.py --board mgkfb-bk7258 --product products/companion/product.json
```

本板已迁入共享工程 `firmware/beken/app/`，由 `board.json` 固定声明双屏眼睛显示与三实体按键，不需要选择变体。
构建前由 `tools/generate_3_0_config.py` 生成板表与配置，输出目录如下：

```text
firmware/beken/app/build/mgkfb-bk7258/companion/default/
├── generated/         生成的板表与外设配置头文件
└── out/
    ├── all-app.bin    完整烧录镜像（地址 0x0）
    ├── app_pack.rbl   仅在原厂工程生成时复制
    ├── ap.bin / cp.bin
    └── ap.elf / cp.elf
```

3.0 版本号来自仓库根 `VERSION`，2.x 回归对照基线保留为 `2.1.6 / 71`（见
[ADR 0003](../../adr/0003-beken-bk7258-platform.md)）。
打包本地验证固件：

```bash
python3 tools/package_validation_firmware.py --board mgkfb-bk7258 --product products/companion/product.json
```

GitHub 发布流程见[参与开发](../../../CONTRIBUTING.md#固件版本与发布)。

## 测试

```bash
python3 -m unittest discover -s tools/tests -v
bash tools/check.sh
```

主机测试覆盖按键手势、AI 表情、配网文字、双屏缓冲所有权、媒体合同、板卡隔离和打包身份。
涉及 GPIO、屏幕、音频或相机的修改，还需在本板检查显示、配网绑定、AI、微信通话和 H5 实时查看。

## 排查

先查询下方命令列表。若列出 `AT+LOGLEVEL`，用 `ap_cmd xt AT+LOGLEVEL` 记录原值，再用 `ap_cmd xt AT+LOGLEVEL APP 4` 短时调试。结束后恢复原值。详细日志会增加负载，分享前先脱敏。

- **无法配网**：先确认网络初始化完成，再检查热点和已存网络的连接状态。
- **手机未自动打开配网页**：连接设备热点后，用浏览器打开 `http://192.168.6.1`。
- **屏幕不亮**：先核对固件板卡和配置，再检查 GPIO52 供电及 GPIO25 背光。LCD1 为左眼，QSPI1 GPIO2/3/4、DC5、RESET45；LCD2 为右眼，QSPI0 GPIO22/23/24、DC7、RESET6。
- **相机无画面**：检查 GC2145 ID 及发送帧数。相机电源 GPIO49、复位 GPIO28、控制总线 GPIO42/43；DVP 引脚 GPIO27、29…39 需要正确复用。
- **无声音或音量不变**：单击 S1/S3 核对音量，检查供电 GPIO52 与功放 GPIO50。
- **快捷呼叫失败**：确认已绑定、联系人同步完成，并检查该构建启用了哪些呼叫方式。

3.0 控制台启用时，在 115200 波特率的 CP 串口先发第一行。`ap_cmd` 把输入交给 AP，`xt` 转发给小钛，也可写 `ap_cmd xiaotai AT+HELP`。只有帮助中列出的查询才能继续。

```text
ap_cmd xt AT+HELP
ap_cmd xt AT+VERSION
ap_cmd xt AT+NET
ap_cmd xt AT+CALL
```

若只看到 CP 帮助，检查两层前缀。缺少命令时核对镜像和构建选项。3.0 没有 `ota-check`、`ota-status` 别名。详见[串口手册](../../development/SERIAL_COMMANDS.md)。

## 验证状态与已知限制

rc.4 已编译，待实板验证。频繁接听微信语音可能超时，连续挂断可能导致复位。复现时停止连续操作，保留脱敏后的版本、接挂顺序、时间和复位原因。

[旧版实板记录](VALIDATION.md)仅覆盖对应固件。长时间运行、弱网恢复、双讲回声消除、音量保存和双屏异常恢复仍待实板验证。PCB 版次、闪存器件标识、回采电阻和功放时序仍需实物确认。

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
