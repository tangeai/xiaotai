# Xmini-C3 V3 · 3.0 基础版（T1）

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md) · [中文](README.md) · [English](README.en.md)

板卡 ID：`xmini-c3-v3`。仅适用 **V3 接线**，配 128×64 单色 OLED（SSD1306）、ES8311 音频芯片和一个 GPIO9 BOOT 键，没有触摸、摄像头、软件回声消除（AEC）或外部运行内存（PSRAM）。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_xmini-c3-v3_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_xmini-c3-v3_merged.bin) | 2,168,592 | `cda76c9332c93f1c75dc179c23851259a45b1558b02df3100f508f4ff71a520c` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 确认开发板与备份

- 仅支持 V3 接线（I2C0 SDA GPIO0 / SCL GPIO1、功放使能 GPIO10）。早期接线（I2C 在 GPIO3/4、功放在 Flash 供电脚 GPIO11）不支持，请勿混刷。
- USB Serial/JTAG 接口标识不是唯一板号；多板同连时先插拔确认端口并用 `esptool` 核对芯片 MAC。
- 本板使用单槽 [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c3/partitions.csv)（`nvs` 在 `0x9000` 大小 `0x4000`、`phy_init` 在 `0xf000` 大小 `0x1000`、`factory` 在 `0x10000` 大小 `0xff0000`，**无 `otadata` 与 OTA 备用槽**）。整片写入前务必按 [USB 备份与命令说明](AT.md#usb) 在仓外私有目录备份分区表、`nvs` 和 `phy_init`。

### 正式版整片安装

从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载 `v3.0.0_xmini-c3-v3_merged.bin`，对照同页 `v3.0.0_SHA256SUMS.txt` 核验 SHA-256（Windows：`Get-FileHash -Algorithm SHA256 "BIN路径"`；Linux：`sha256sum "BIN路径"`；macOS：`shasum -a 256 "BIN路径"`）。板型或校验值不符就停止。

**整片包会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定，且单槽布局无 OTA 自动回退。** 先备份，关闭串口监视器，用 USB 数据线连接板上 USB Serial/JTAG 口。macOS 请使用 `/dev/cu.*` 并关闭终端自动 DTR/RTS 复位。

**方式一：esptool 命令行（推荐）**

以下示例使用 **esptool 5.x** 连字符子命令（**esptool 4.x** 请将 `write-flash` 改为 `write_flash`，先用 `python3 -m esptool --help` 核对）：

```sh
python3 -m esptool --chip esp32c3 -p <串口> write-flash --verify 0x0 v3.0.0_xmini-c3-v3_merged.bin
```

**方式二：网页烧录工具（本地 BIN）**

1. 用桌面 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)，在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备** 并选中本板串口，确认识别为 ESP32-C3。
2. 选择 **本地 BIN**，打开校验通过的 `v3.0.0_xmini-c3-v3_merged.bin`，确认写入起始地址为 `0x0`（不能用应用槽 `0x10000`），点击 **开始烧录**。
3. 写入校验成功后重启，打开 115200 8N1 串口日志，核对 `xiaotai_app`、发送 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `xmini-c3-v3` 和版本 `3.0.0`（build 1000）。

本板 rc.6 **跳过语音测试**（详见[内存与 Flash 账本](#内存与-flash-账本)与[验证状态与已知限制](#验证状态与已知限制)）。首次使用先检查显示、配网、按键与绑定。

### 保留旧配置的应用升级

如需保留存储区，先备份并按[旧版存储说明](../../../boards/xmini/c3-v3/README.md)核对云环境。用同一 USB 口读回分区表，再用同次构建的工程和应用检查计划（esptool 4.x 请将 `read-flash` 改为 `read_flash`）：

```sh
python3 -m esptool --chip esp32c3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

第二条命令只检查并打印写入计划，不会主动烧录。确认只写 `0x10000` 的 `xiaotai_app.bin`，布局不符时停止。只写应用时不要用全工程烧录或 `write-flash @flash_args`：它们会改写引导程序和分区表。只写应用也不代表运行时不写 NVS，连接已保存网络可能更新网络历史。

## 首次使用

正常上电或复位时请松开 GPIO9 BOOT 键，避免进入下载模式。

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

1. **配置 Wi-Fi**：已有 Wi-Fi 记录时设备会先尝试连接。没有记录时，连接名称以 `XiaoTai-` 开头的设备开放热点（提示“无互联网”属正常），打开 `http://192.168.6.1` 选择 2.4 GHz 网络并提交密码。也可通过本机 USB 控制台发送 `AT+NET WIFI <网络名十六进制> <密码十六进制或->`（开放网络第二项用 `-`）；十六进制不是加密，切勿把实际命令贴到日志或工单中。
2. **扫码或手动绑定**：联网未绑定时，128×64 单色屏以紧凑 ASCII 状态界面显示绑定二维码与六位数字验证码（保留前导零）：
   - **扫码绑定**：用手机扫描屏幕二维码，打开 `<服务地址>/bind/qr/open?code=<6位码>`（默认 `https://xiaotai.chat/bind/qr/open?code=<6位码>`）按页面提示完成授权；
   - **手动绑定**：在浏览器登录[小钛设备页](https://xiaotai.chat/devices)，进入「添加设备」并输入屏幕上的六位验证码；码过期时等待屏幕刷新并使用新码。
3. **核对上线状态**：绑定成功后屏幕切为 `BOUND` 状态，可通过串口 `AT+STATUS` / `AT+NET` / `AT+BIND` 复核上线情况。

### GPIO9 BOOT 单键交互映射

本板仅有一个软件可读物理按键（GPIO9 BOOT，作为主按键 `main`，低有效、内部上拉、80 ms 去抖）。完整产品规约见[小钛交互规约](../../../products/companion/INTERACTION_SPEC.md)，3.0 固件状态屏（`app/status_panel/src/live_screen.c`）映射如下：

| 状态 | 操作 | 行为 |
|---|---|---|
| 待机 | 单击 | 发起 AI 对话（受当前 3.0 语音内存限制影响，见下文） |
| 待机 / AI 活跃中 | 双击 | 快捷语音呼叫通讯录首位有效联系人（微信排前、设备排后；空列表时不呼叫） |
| AI 播报中 | 单击 | 打断当前播报并继续聆听 |
| AI 连接中 / 任意子态 | 连接中单击或双击；任意子态长按 0.7 s | 退出 AI 对话回待机 |
| 来电振铃 | 单击 / 双击或长按 0.7 s | 单击接听；双击或长按 0.7 s 拒接 |
| 呼出 / 通话中 | 单击 | 取消呼出或挂断通话 |
| 多人对讲房内 | 按住 / 松开 | 按住开麦发言（PTT），松开停麦回听（待机不绑定入房，房内不绑定双击退房） |
| 绑定待本机确认 / 失败或取消 | 单击 | 待确认时确认绑定；失败或取消态重试绑定 |
| 待机 | 按满 3 秒且未到 10 秒时松手 | 仅重新配网，保留绑定身份 |
| 待机 | 按满 10 秒 | 立即恢复出厂设置，即使此时松手也会清除凭据和 Wi-Fi 配置 |

## 规格

| 项 | 内容 |
|---|---|
| 芯片 / 框架 | ESP32-C3，16 MB Flash，384 KiB 主 D/IRAM（总 SRAM 400 KiB 含 16 KiB 缓存），**无 PSRAM** / **ESP-IDF v6.1.1**（兼容 `6.1.0`） |
| 屏幕 | 128×64 1 位单色 OLED（SSD1306，I2C0 `0x3C` 或备选 `0x3D`，SDA GPIO0 / SCL GPIO1，400 kHz） |
| 音频 | ES8311（I2C0 `0x18` 或备选 `0x19`），I2S0（MCLK GPIO8、BCLK GPIO7、WS GPIO5、DIN GPIO6、DOUT GPIO4），功放使能 GPIO10（高有效） |
| 按键 | GPIO9 BOOT（主按键 `main`，低有效、内部上拉、80 ms 去抖） |
| 网络 | 芯片自带 2.4 GHz Wi-Fi，支持热点网页配网与串口配网 |
| 没有 | 摄像头、触摸、PSRAM、软件回声消除（AEC）、OTA 备用槽 |
| 级别 / 交互 | T1 / `display-key` + `compact` 紧凑 ASCII 状态屏（关闭中文字库以省约 230 KB Flash） |

### 交互降级

共享产品 [`companion`](../../../products/companion/product.json) 按本板的 T1 级别装配。生成器自动将渲染栈定为 `status`（`xiaotai_status_panel`，不编入 LVGL、`xiaotai_ui_core` 与中文字库），交互降为 `display-key`（屏幕显示、单键导航），布局为 `compact`。裁剪规则：

- 单色小屏不采用大屏 LVGL 界面，也不包含尚未合入 3.0 的后续单色经典布局；无触摸退到物理按键（P5）。
- T1 不带插件（P6）。
- 没有摄像头时省略视频组件与视频编码（P4）。

## 音视频参数

3.0 默认网络音频为 G.711 A 律（PCMA，`alaw`），8 kHz 单声道。

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S0 两槽（麦克风 + 芯片回采），MCLK 256×，DMA 4 描述符 × 240 帧，麦克风增益 24 dB |
| 放音 | ES8311，16 kHz 16 位两槽；功放 GPIO10 高电平开启后延时 120 ms；音量 `1–100` 映射到 `-46.0..+3.5 dB`（0.5 dB 步进，含 +3.5 dB 功放电平补偿），`0` 为静音（`-95.5 dB`） |
| 回声消除（AEC） | **无软件 AEC**：ESP32-C3 芯片依赖清单（[`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c3/main/idf_component.yml)）未引入 `esp-sr`，`port/CMakeLists.txt` 不编入 `xiaotai_aec_backend` |
| 视频 | 无：T1 不编摄像头组件（`xiaotai_hal_camera`）、视频编码和彩屏整帧缓冲 |

## 环境与依赖

当前 3.0 发布构建使用 **ESP-IDF v6.1.1**（`dependencies.lock` 与 `net/rtc/sources.json` 兼容 `6.1.0` / `6.1.1`，RISC-V 工具链 `riscv32-esp15.2.0_20251204`）。依赖组件由 [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c3/main/idf_component.yml) 钉版本（`esp_codec_dev` 1.6.2、`mqtt` 1.1.0）。

SSD1306 驱动是仓库自有纯 C 驱动（`hal/drivers`），不依赖原厂组件。可选 TiRTC 来自官方组件仓的 ESP-IDF 6.1 库 2.6.3（[`net/rtc/sources.json`](../../../net/rtc/sources.json) 的 `esp32c3-idf6.1`，ABI 要求 `picolibc` + 1000 Hz 节拍），只取包核对哈希，不入仓库。

## 原理图与硬件资料

硬件事实见 [`boards/xmini/c3-v3/board.json`](../../../boards/xmini/c3-v3/board.json)、身份观察记录见 [`boards/xmini/c3-v3/board-identity.json`](../../../boards/xmini/c3-v3/board-identity.json)、接线与旧存储迁移说明见[板级说明](../../../boards/xmini/c3-v3/README.md)；接线沿用 2.x 板包的 V3 接线。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)，入口为 [ESP-IDF 共享应用](../../../firmware/esp-idf/app/main/main.c)。板级接线从 `board.json` 自动生成，不带板级钩子。

[芯片配置](../../../firmware/esp-idf/common/chips/esp32c3/sdkconfig.defaults)启用按需 MQTT 事件载荷（`CONFIG_XIAOTAI_PORT_MQTT_PAYLOAD_ON_DEMAND=y`）、紧凑订阅表（`CONFIG_XIAOTAI_FRAMEWORK_COMPACT_SUBSCRIBERS=y`）、热点网页配网与串口配网。

## 编译

在仓库根目录选择以下一种构建，`<构建输出目录>` 须为空或不存在。显式关闭 TiRTC 自动选择时请使用 `--tirtc-dir ""`（空格加空引号，兼容 Bash 与 Windows PowerShell）：

```sh
python3 tools/build.py --board xmini-c3-v3 --out <构建输出目录> --tirtc-dir ""
```

带 TiRTC 时，先取官方库，再生成工程（自动叠加 `sdkconfig.tirtc`，配置 `picolibc` 与 1000 Hz 节拍）：

```sh
python3 tools/tirtc_sources.py fetch esp32c3-idf6.1
python3 tools/build.py --board xmini-c3-v3 --out <构建输出目录> --tirtc-dir tirtc-sdk/esp32c3-idf6.1
```

生成工程在 `<构建输出目录>/project`，应用在 `<构建输出目录>/build/xiaotai_app.bin`。链接 TiRTC 不代表3.0 正式版可正常建立语音会话，原因见[内存与 Flash 账本](#内存与-flash-账本)。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

### 内存与 Flash 账本

历史基线记录（2026-12-18，ESP-IDF 6.1.0 干净树、默认构建无 TiRTC、按体积优化）：

| 项 | 字节 | 说明 |
|---|---|---|
| 静态 DRAM：`.data` + `.bss` | 13 436 + 42 504 = **55 940** | 全部组件合计 |
| IRAM 代码（C3 的 IRAM 与 DRAM 同一块 SRAM） | **50 750** | |
| DRAM 段合计 | 106 690 / 321 296（33.21%） | 剩 214 606 字节给堆、任务栈和 Wi-Fi 运行时 |
| Flash 代码 `.text` | **925 504** | |
| Flash 数据 `.rodata` 等 | **247 598** | |
| 整个镜像 | 1 237 074（`.bin` 0x12e1c0） | 应用槽 `0xff0000`，用了 7% |
| 其中 3.0 各层（`xiaotai_*`、板包、`main`） | DRAM 22 732，Flash 代码 153 548，Flash 数据 5 283 | 最大的是网络引擎（Flash 36 422）、端口层、共用 L6 应用（DRAM 4 341） |

### 历史记录

配网开关对照（2026-12-26，ESP-IDF 6.1.1，不带 TiRTC）：启用热点网页和串口配网后，镜像 1 585 920 字节，DRAM 段占用由 154 236 增至 154 426 字节，链接区剩余 166 870 字节。该数值不含运行时热点、网页服务与连接开销，不能当作在线空闲堆。`v3.0.0-rc.6` 带 TiRTC 整片包大小为 2 120 096 字节。

当前 3.0 内存裁剪与真实语音限制（#422）：

- 通讯录默认留 16 个设备和 16 个微信联系人，上限可通过构建选项 `XIAOTAI_DESK_CONTACTS_MAX` 调整（16～64，两类各算）。
- 单色屏仅占 1 KB 页缓冲（驱动内）加状态屏 8 行 RGB565 条带（2 KB，运行时申请），没有整帧彩色缓冲；无触摸 T1 同时关闭中文字库。
- `core/media/src/pipeline.h` 已按无外部内存将 AI 突发放音队列缩减为 400 ms（`BURST_BYTES_INTERNAL = 3,200` 个 `uint16_t` 槽位，即 `6,400 B` / `6.25 KiB`）。
- **硬性瓶颈**：`net/rtc/sources.json` 当前锁定的官方 `esp32c3-idf6.1` TiRTC 2.6.3 Mini 库固定为 3 条各 `32,768 B` 的 `rtc_thread` 线程栈（仅三线程栈即需 `98,304 B`，另含 `tg_taskq` 与运行堆）。在无 PSRAM 的 ESP32-C3（384 KiB 主 D/IRAM）上，即便收紧应用层内存，创建第 3 条固定 32 KiB 线程栈时仍因内部连续内存不足而 OOM，导致 rc.6 无法正常建立 AI 语音或通话会话。

## 排查

- **烧完看不到开机日志**：控制台在 USB Serial/JTAG 口上，换数据线或重新插拔后再开 115200 8N1 串口；macOS 注意选用 `/dev/cu.*` 并关闭终端自动 DTR/RTS 复位。
- **日志出现 `hal live prepare failed: <错误码>`**：板表未初始化成功，网络、界面与串口命令都不会启动，此时发 AT 命令无回应。先查 I2C0（SDA GPIO0、SCL GPIO1）接线和供电：ES8311（`0x18` 或 `0x19`）、SSD1306（`0x3C` 或 `0x3D`）任一个不应答都会失败。
- **串口能看日志、发命令没反应**：等日志出现 `interactive console started (active=1)` 后再发 `AT+HELP`（列出当前固件实际注册的命令）。出现 `interactive console init failed` 时屏和网络照常，只是没有串口控制台。本板不注册 AT+UI、AT+UI PERF、AT+COMPANION 或桌面样例的 AT+HAL。
- **没联网**：发 `AT+NET`，`connected=1` 表示已连上，`state=unconfigured` 表示没有保存 Wi-Fi，`provisioning=1` 表示正在配网。
- **屏上下或左右颠倒**：板表默认 `mirror_x: true`、`mirror_y: true`，若不同批次模组方向相反再按实板核对。
- **运行中内存不足或语音立即退回待机**：无 PSRAM 机型发 `AT+MEM` 查看 `kind=internal` 的当前剩余与 `min_free`；rc.6 受上述 TiRTC 2.6.3 固定 32 KiB 线程栈限制，AI 语音会触发内存不足并退回待机。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

- **`v3.0.0-rc.6`（build 6）**：已编译并完成主机验包（ESP-IDF v6.1.1、TiRTC 2.6.3），整片安装、显示、物理按键与全新配网/绑定**待实板验证**；语音测试**跳过**。`boards/xmini/c3-v3/board.json` 保持 `status: bring-up`。
- **历史实板观察（`3.1` 分支 PR #1156 仅写 `factory` 应用槽实板记录，非 `3.0` / `v3.0.0-rc.6` 基线）**：该次 `3.1` 实板观察到 OLED 首帧日志、沿用已有 Wi-Fi 与绑定联网、登录、联系人同步与 MQTT 心跳正常，未做物理按键与全新配网验收；`AT+AI START` 仍因官方 TiRTC 2.6.3 固定 32 KiB `rtc_thread` 线程栈内存不足失败并回到待机。PR #1156 的 C3 I2C/GPIO 静态表收缩仅合入 `3.1` 分支、不在 `3.0` / `v3.0.0-rc.6` 中，该记录不替代 `v3.0.0-rc.6` 整片包的实板验收。
- **芯片指纹状态**：`boards/xmini/c3-v3/board-identity.json` 仅记录来自清单、配置与历史合入实测的脱敏硬件事实，芯片硅版次与 Flash JEDEC ID 待实机 `esptool` 探针补录。
- 设备和微信联系人默认各留 16 个，按平台返回顺序截取。未留下的联系人不能从本板拨出；未留下的设备仍可呼入，来电显示设备号。
- 仅支持 V3 接线；早期接线（功放在 Flash 供电脚 GPIO11）不支持。
- 本板使用单槽 `factory` 布局且 3.0 共享工程默认关闭在线升级（OTA），不支持双槽 OTA 自动回退。
