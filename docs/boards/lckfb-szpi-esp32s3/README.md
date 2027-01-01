# 立创·实战派 ESP32-S3 · 3.0 共享工程

<a id="立创实战派-esp32-s3--30-基础版"></a>

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md) · [固件下载与发布说明](../../downloads.md#sha-256)

[中文](README.md) · [English](README.en.md)

板卡 ID：`lckfb-szpi-esp32s3`（`xiaotai_app`），适用 PCB V1.0.1。3.0 正式版见
[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)。同一块板的
[2.x 正式版 `lckfb-esp32s3`](../lckfb-esp32s3/README.md) 使用独立工程，不要混用两个工程的产物。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_lckfb-szpi-esp32s3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_lckfb-szpi-esp32s3_merged.bin) | 6,037,088 | `7016dfa7a27c87a04963b83dd5074c4edf5eb5f351e0a3436d1739fc35a25c01` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 确认开发板（USB 防串板与 MAC 核对）

> **警示：防止跨板混刷。** ESP32-S3 原生 USB Serial/JTAG 的 VID/PID（`0x303a:0x1001`）并非唯一板号。
> 多块 ESP32-S3 同接一台主机时，必须核对板面丝印（`SZPI ESP32-S3` / `PCB V1.0.1`）、拔插确认对应串口，
> 并用 `esptool read-mac` 核对芯片 MAC。

本板采用 **Octal PSRAM（8 MiB）+ PCA9557（0x19）**，严禁与 **M5Stack CoreS3-Lite（Quad PSRAM + AW9523）**
的镜像混刷；混刷会导致外部 RAM 初始化失败或外设无响应。

在 macOS 上请选用对应的 `/dev/cu.*` 设备，并在串口工具中关闭自动切换 DTR/RTS，避免打开监视器时意外触发复位或进入下载模式。

### 正式版整片安装（命令行与网页烧录）

从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载
`v3.0.0_lckfb-szpi-esp32s3_merged.bin`，对照同页 `v3.0.0_SHA256SUMS.txt` 核验 SHA-256
（Windows 用 `Get-FileHash -Algorithm SHA256`，Linux 用 `sha256sum`，macOS 用 `shasum -a 256`）。板型或校验值不符就停止。

**整片包从 `0x0` 写入会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 写入前请关闭串口监视器，先在仓外私有目录备份分区表
（`0x8000`，4 KiB）、NVS（`0x9000`，24 KiB）和 `otadata`（`0x10000`，8 KiB）；详见 [USB 备份说明](AT.md#usb)。

```sh
# 1. 核对芯片 MAC 并备份分区表、NVS 与 otadata（仅适用 legacy-dual-ota 布局）
python3 -m esptool --chip esp32s3 -p <串口> read-mac
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x8000 0x1000 szpi-pt.bin
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x9000 0x6000 szpi-nvs.bin
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x10000 0x2000 szpi-otadata.bin

# 2. 校验 SHA-256 后从 0x0 写入整片镜像
python3 -m esptool --chip esp32s3 -p <串口> write-flash --verify 0x0 v3.0.0_lckfb-szpi-esp32s3_merged.bin
```

也可用 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)完成整片烧录：

1. 在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备** 并选择已核对的本板串口，确认识别到 ESP32-S3。
2. 切换至 **本地 BIN**，打开已核验 SHA-256 的 `v3.0.0_lckfb-szpi-esp32s3_merged.bin`（不要选 2.x 的 `lckfb-esp32s3` 镜像）。
3. 确认起始地址为 `0x0`，点击 **开始烧录** 并保持 USB 连接直到完成。
4. 重启后打开 115200 8N1 串口日志，核对项目名 `xiaotai_app`，发 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `lckfb-szpi-esp32s3` 与版本 `3.0.0`（build 1000）。

> **整片首刷与双槽试启动的确认日志差异**：整片 `0x0` 首刷的初始 `otadata` 会直接置 `ota_seq=1` 为已生效状态，
> 不会进入待验证试启动流程，因此开机日志**不会打印** `confirmed valid (rollback cancelled)`，属正常行为。
> 仅通过双槽非活动槽试启动待验证镜像时，固件才会在确认完成后打印 `confirmed valid (rollback cancelled)`。

### 写入非活动槽

适用于已启用回退的兼容双槽板。先备份，读回板上分区表，确认 `nvs` 在 `0x9000`、`otadata` 在 `0x10000`，再读取启动记录。
2.0.0 起的布局通常为 `ota_0` 在 `0x20000`、`ota_1` 在 `0x720000`，以实际读回值为准。仅写非活动槽和试启动记录可保留原应用与 NVS，跨版本配置兼容性待实板验证。

```sh
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x10000 0x2000 board_otadata.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project --port <串口> --protect-below 0x20000 --after hard-reset --board-partition-table board_pt.bin --board-otadata board_otadata.bin
# 工具只打印写入计划。不要复制其他设备的槽地址。
```

按工具输出顺序执行。先写应用，校验成功后再更新 `otadata`。只完成第一步时，设备仍从原槽启动。布局不符或任一步失败就停止。

- **自动退回**：双槽试启动新固件后，若设备已绑定且存在自动连接的 Wi-Fi，须在本次登录后向云端上报设备资料成功才尝试确认；若未绑定或无自动连接网络，则在开机满 10 秒后尝试确认。确认前重启、崩溃或断电会退回原槽（待实板验证）。
- **不会退回的情况**：双槽试启动确认后不再退回，联不上网也一样；整片 `0x0` 首刷因直接置 `ota_seq=1`，不存在旧槽回退。
- **工具报 `has not confirmed itself yet`**：说明当前试启动槽尚未确认，不能当作退路。等串口日志出现 `confirmed valid (rollback cancelled)` 后再重新读 `otadata`，不要只按开机时间判断。

退回依赖板上原有支持回滚的引导程序，2.0.0 起的 2.x 固件与 3.0 `legacy-dual-ota` 布局均已启用。

### 本地构建的首次分文件写入

早期 3.0 单槽板可能报 `board has no app slot ota_0`，不要绕过检查。空板或确需改布局的单槽板先备份，核对同次构建的 `flasher_args.json`，
再进入 `<构建输出目录>/build` 执行下列命令。它会写引导程序、分区表、启动记录和应用。

```sh
python3 -m esptool --chip esp32s3 -p <串口> write-flash @flash_args
```

对需保留原应用的 2.x 双槽板，只按非活动槽流程操作。无法启动时按住 BOOT 再按 RST 进入下载模式。

## 首次使用

正常上电或复位时请松开 BOOT，以免进入下载模式。应用启动后有约 0.2 秒的按键保护窗口，期间误按 BOOT 不会中断启动。

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

1. **配置 Wi-Fi**：没有存过 Wi-Fi 时，屏幕显示配网引导并广播开放热点 `XiaoTai-XXXX`（无密码）。用手机连接该热点（提示“无互联网”属正常）；配网页未自动弹出时访问 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi 并提交密码。已存 Wi-Fi 连续 5 次连不上时也会重新打开热点且保留原设置。
2. **扫码或手动绑定**：联网后屏幕同时展示绑定二维码与六位数字验证码（保留前导零）。
   - **扫码绑定**：用手机扫描屏幕二维码，打开 `https://xiaotai.chat/bind/qr/open?code=<6位码>` 按页面提示确认即可。
   - **手动绑定**：若不便扫码，在浏览器登录[小钛设备页](https://xiaotai.chat/devices)，进入“添加设备”并输入屏幕上的六位验证码；码过期时使用刷新后的新码。
3. **进入首页**：绑定成功后自动进入 [LVGL 小钛界面](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)，可通过触摸屏或 GPIO0 BOOT 键操作。开机仅初始化屏、背光和按键，音频和摄像头按需开启。

### GPIO0 BOOT 键交互映射

板上 **BOOT 键（GPIO0，主按键 `main`）紧邻 RST 复位键**，日常按压时请确认手感位置，避免误触 RST 导致设备重启或误入下载模式。完整规约见[小钛交互规约](../../../products/companion/INTERACTION_SPEC.md)。

| 状态 | 操作 | 行为 |
|---|---|---|
| 待机 | 单击 | 唤起 AI 对话 |
| 待机 / AI 对话中 | 双击 | 快捷语音呼叫首位有效联系人（微信排前、设备排后；空列表时不呼叫，待机弹微信授权二维码） |
| AI 播报中 | 单击 | 打断当前播报并继续聆听 |
| AI 任意子态 | 长按 0.7 s | 退出 AI 对话回待机 |
| 来电振铃 | 单击 / 双击或长按 0.7 s | 单击接听；双击或长按 0.7 s 拒接 |
| 呼出 / 通话中 | 单击 | 取消呼出或挂断通话 |
| 多人对讲房内 | 按住 / 松开 | 按住开麦发言（PTT），松开停麦回听（待机不绑定入房，房内不绑定双击退房） |
| 待机 | 按满 3 秒且未到 10 秒时松手 | 仅重新配网，保留绑定身份 |
| 待机 | 按满 10 秒 | 立即恢复出厂设置，即使此时松手也会清除凭据和 Wi-Fi 配置 |

## 规格

| 项 | 内容 |
|---|---|
| 芯片 / 框架 | ESP32-S3（QFN56，rev v0.2；模组 `ESP32-S3-WROOM-1-N16R8`）/ **ESP-IDF v6.1.1** |
| 硬件版次 | PCB V1.0.1（实测指纹见 [`board-identity.json`](../../../boards/lckfb/szpi-esp32s3/board-identity.json)） |
| 存储 | 16 MiB QIO Flash（80 MHz）/ 8 MiB Octal PSRAM（80 MHz） |
| 屏幕 / 触摸 | 320×240 LCD（ST7789，SPI）/ FT5x06（I2C0 0x38） |
| IO 扩展 | PCA9557（I2C0 0x19：IO0 屏片选、IO1 功放使能、IO2 摄像头供电） |
| 按键 | GPIO0 BOOT（主按键 `main`，紧邻 RST 键） |
| 麦克风 / 喇叭 | ES7210（I2C0 0x41，TDM 4 槽，双麦 + 电气回采）/ ES8311（I2C0 0x18）+ 功放 |
| 摄像头 | DVP，GC0308（PID `0x9b`，SCCB `0x21`）或 GC2145（PID `0x2145`） |
| 网络 / 级别 | 2.4 GHz Wi-Fi，热点配网 / T2 |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES7210，16 kHz 16 位，I2S0 TDM 4 槽（MIC1、回采参考、MIC2、空），MIC1/MIC2 增益 24 dB |
| 放音 | ES8311，16 kHz 16 位双声道，I2S0 标准模式（槽宽 32 位，与采集共用 BCLK）；音量 1–100 映射到 −46.0–+3.5 dB（按 0.5 dB 步进，含 +3.5 dB 功放电平补偿），0 为静音（−95.5 dB） |
| 外部回声消除（AEC） | `esp-sr` 2.6.1，以 MIC1 人声与 MIC3 电气回采为参考输入；本板启用 `CONFIG_SPIRAM_MODE_OCT=y`（Octal PSRAM），当前 3.0 源码（`port/esp-idf/audio_aec_sr.c`）仅对 Quad PSRAM 机型启用内部 SRAM 路径，本板 AEC 实际分配在外部 Octal PSRAM（`mem=external`） |
| 内存水位策略 | 8 MiB Octal PSRAM（80 MHz）承载 Wi-Fi/lwIP 动态缓冲与摄像头双帧缓冲；内部 RAM 预留 128 KiB（`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072`），Wi-Fi 静态 RX/TX 池与 RX BA 窗口均收敛至 6，摄像头 DMA 单块上限 8 KiB，兼顾音视频通话期内部 DMA 连续块余量 |
| 摄像头与编码 | 320×240 YUV422，XCLK 20 MHz，帧缓冲 2 个在 PSRAM；软件 JPEG（`esp_new_jpeg`，4:2:0，质量 60）每帧单独成 MJPEG 关键帧，发出前过核心层帧检查 |

## 环境与依赖

当前应用工具链固定 **ESP-IDF v6.1.1**（提交 `051e4c4eb20346e043cdd47bc388fde75ff8af63`，Xtensa 工具链 `esp-15.2.0_20251204`）。
从仓库根执行 `. tools/activate_esp_idf.sh` 后可用 `idf.py -C firmware/esp-idf/app --version` 核对版本；缺少工具链时运行 `bash tools/setup_esp_idf.sh esp32s3`。

依赖组件由 [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32s3/main/idf_component.yml) 钉版本：
`esp_codec_dev` 1.6.2、`esp32-camera` 2.1.7、`esp_new_jpeg` 1.0.2、`mqtt` 1.1.0、`esp-sr` 2.6.1（`esp-dl` 锁定 `>=3.3.12,<3.3.16`）。
TiRTC SDK 只从官方组件仓拉取并核对哈希，不入仓库。

## 原理图与硬件资料

硬件事实见 [`boards/lckfb/szpi-esp32s3/board.json`](../../../boards/lckfb/szpi-esp32s3/board.json)、
实测硬件指纹见 [`boards/lckfb/szpi-esp32s3/board-identity.json`](../../../boards/lckfb/szpi-esp32s3/board-identity.json)，
板级接线说明见[板级说明](../../../boards/lckfb/szpi-esp32s3/README.md)；原理图以立创开发板官方资料为准。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)。工程是各板共用的
[`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt)，S3 的依赖与 `sdkconfig` 默认值在
[`firmware/esp-idf/common/chips/esp32s3`](../../../firmware/esp-idf/common/chips/esp32s3)。

默认界面和启动入口见[共用应用说明](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)。
改了 `board.json` 不用手工重新生成：每次构建都会在 `<构建输出目录>/project/generated/` 自动生成板表与引脚配置。

`sdkconfig.defaults` 中以下与 S3 内存和摄像头相关的设置不要随意放开：
`CONFIG_SPIRAM_MODE_OCT=y`（本板为八线 PSRAM）、`CAMERA_PSRAM_DMA` 保持关闭（驱动有编译期检查），
以及摄像头 DMA 单块上限保持 8 KiB（保障通话时内部 RAM 连续块余量，由主机用例锁住）。

## 编译

```sh
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1   # 只需取一次
. tools/activate_esp_idf.sh
python3 tools/build.py --board lckfb-szpi-esp32s3 --out <构建输出目录>
```

`<构建输出目录>` 须为空或不存在。工程生成在 `project/`，编译产物在 `build/`，应用文件是 `build/xiaotai_app.bin`。

第一条把 TiRTC 官方库取到 `tirtc-sdk/esp32s3-idf6.1`，构建时自动带上并打印 `tirtc: <库的路径>`。
不取库也能编译，但会打印 `WARNING` 且产物不含 AI 对话、通话与实时查看能力。
库放在别处时用 `--tirtc-dir <目录>` 指定；显式关闭 TiRTC 时请传 `--tirtc-dir ""`（使用空格加空引号，避免 PowerShell 丢弃 `--tirtc-dir=` 的空值）。

带 TiRTC 时会自动叠加 `sdkconfig.tirtc`，切到官方库要求的 picolibc 与 1000 Hz 节拍。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

维护旧版回归时，见[实战派 2.x 工具与 3.0 测试对照](legacy-tools.md)。

## 排查

- **烧完看不到开机日志**：控制台在 USB Serial/JTAG 口上，换数据线或重插拔后再开 115200 串口；macOS 注意选用 `/dev/cu.*` 并关闭终端自动 DTR/RTS 复位。
- **PSRAM 初始化失败**：若启动日志出现 PSRAM 模式错误并重启，检查是否误刷了 CoreS3-Lite（Quad PSRAM）镜像；本板必须使用 `lckfb-szpi-esp32s3`（Octal PSRAM）镜像。
- **屏不亮**：先查开机日志是否有 `hal live prepare failed`。屏片选在 PCA9557（0x19）IO0 上，扩展器不应答时板表初始化会失败。
- **触摸无响应或坐标异常**：本板已在 `board.json` 中固定 `touch_mirror_x: true`、`touch_swap_xy: true` 以匹配 ST7789 横屏方向（FT5x06，I2C0 `0x38`）。排查时先核对 I2C0 接线与供电，再参照 [AT 速查](AT.md) 中的界面诊断命令（AT+UI 查看当前页面与分辨率、AT+UI PERF 检查刷新耗时与错误计数），并观察 `+UI-TOUCH` 输出中的 `failed_reads` 与 `stack_free` 字段。
- **没有声音**：放音走 ES8311（0x18），采集走 ES7210（0x41），功放由 PCA9557（0x19）IO1 控制；运行 `AT+STATUS`、`AT+MEM` 核对模块就绪与内存水位，排除硬件接触问题。
- **摄像头不出帧**：摄像头按需打开，开机日志里不会主动初始化。打开实时查看或视频通话时检查传感器 PID 日志（GC0308 为 `0x9b` / 地址 `0x21`，GC2145 为 `0x2145`）；PID 异常多为 PCA9557 IO2 供电或 XCLK 异常。
- **整片首刷后未见 `confirmed valid (rollback cancelled)`**：属于正常现象。整片 `0x0` 刷写直接置 `ota_seq=1`，不会触发双槽试启动确认；仅双槽非活动槽 OTA/试启动待验证镜像时才打印该日志。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

以下基线按实际测试镜像分别记录，未测或未闭环项均如实标注待实板验证。

#### 已实板验证（`v3.0.0-rc.5` 基线，PCB V1.0.1）

- **离线基础项**：上电启动、ST7789 显示与背光（含 [#969](https://github.com/tangeai/xiaotai/pull/969) 片选前 Mode 2 预热）、FT5x06 触摸、GPIO0 BOOT 键及串口 AT 诊断全部通过。
- **在线稳定性项**：AI 语音对话 24/24 通过；活跃会话 NVS 调音持久化 20/20 通过；长稳内存观测 0 B 内存漂移 PASS。
- **专项缺陷闭环验证**：[#969](https://github.com/tangeai/xiaotai/pull/969)（ST7789 预热）、[#1158](https://github.com/tangeai/xiaotai/pull/1158)（实时查看断网、并发状态查询与启动稳定性）、[#1183](https://github.com/tangeai/xiaotai/pull/1183)（绑定二维码 `/bind/qr/open?code=` 入口与六位码）、[#1221](https://github.com/tangeai/xiaotai/pull/1221)（来电抢占多人对讲保留房间分配）、[#1222](https://github.com/tangeai/xiaotai/pull/1222)（多人对讲开麦保留共享音频输出）均已完成实板验证。

#### 待实板验证（`v3.0.0-rc.6` 镜像与未闭环项）

- `v3.0.0-rc.6`（build 6）为当时的候选镜像，已完成编译与主机验包，尚待在实板上复测上述核心链路。
- 尚未闭环的手工与异常场景仍待实板复测：2.x→3.0 非活动槽就地升级及断电自动回退、真断电冷启动、强双讲/弱网长稳压测以及全量手工交互项回归。
- 3.0 共享工程默认关闭云端在线升级（OTA），`boards/lckfb/szpi-esp32s3/board.json` 当前保持 `status: bring-up`，待全量手工验收闭环后再切换状态。
