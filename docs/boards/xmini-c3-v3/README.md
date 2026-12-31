# Xmini-C3 V3 · 3.0 基础版（T1）

[返回开发板目录](../README.md)

`xmini-c3-v3` 仅适用 V3 接线，配 128×64 单色屏、一个 BOOT 键，没有触摸、摄像头或外部运行内存（PSRAM）。

## 烧录

### 候选版整片安装

从 [rc.4 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 下载 `v3.0.0-rc.4_xmini-c3-v3_merged.bin`，对照同页 `v3.0.0-rc.4_SHA256SUMS.txt` 核验 SHA-256。板型或校验值不符就停止。

**整片包会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 先备份，确认可重新配网、绑定后，用 USB 数据线接板上 USB Serial/JTAG 口，关闭串口监视器。用 esptool 将整片包从 `0x0` 写入，不能用应用槽地址。写入校验成功后重启，核对版本 `3.0.0-rc.4`（build 4）。

本板 rc.4 **跳过语音测试**。首次使用先检查显示、配网和绑定。

### 保留旧配置的应用升级

如需保留存储区，先备份并按[旧版存储说明](../../../boards/xmini/c3-v3/README.md)核对云环境。用同一 USB 口读回分区表，再用同次构建的工程和应用检查计划。

```sh
python3 -m esptool --chip esp32c3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

第二条命令只检查并打印写入计划。确认只写 `0x10000` 的 `xiaotai_app.bin`，布局不符时停止。只写应用时不要用全工程烧录 或 `write-flash @flash_args`：它们会改写引导程序和分区表。只写应用也不代表运行时不写 NVS，连接已保存网络可能更新网络历史。

## 首次使用

用 BOOT 键操作，正常启动时松开它。没有热点时先按[排查](#排查)确认启动模式和网络状态。联网后按单色屏提示完成绑定，核对上线状态。

已有 Wi-Fi 记录时，设备先尝试连接。没有记录时，可连接名称以 `XiaoTai-` 开头的设备热点，打开 `http://192.168.6.1` 选择网络并提交密码。

也可以通过本机 USB 控制台发送 `AT+NET WIFI <网络名十六进制> <密码十六进制或 ->`，开放网络用 `-`。十六进制不是加密，不要把实际命令贴到日志或工单中。两种方式都待实板验证。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-C3，16 MB Flash，没有 PSRAM |
| 屏幕 | 128×64 单色 OLED（SSD1306，I2C） |
| 音频 | ES8311（I2C 0x18 或 0x19），一路麦克风 + 芯片回采，功放 GPIO10 |
| 按键 | BOOT（主按键） |
| 网络 | Wi-Fi |
| 没有 | 摄像头、触摸 |
| 级别 | T1 |

### 交互降级

共享产品 [`companion`](../../../products/companion/product.json) 按这块板的 T1 级别装配。交互自动降为 `display-key`（屏幕显示、按键导航），布局为 `compact`。生成器按以下规则裁剪：

- 单色小屏不采用大屏布局；无触摸就退到按键（P5）。
- T1 不带插件（P6）。
- 没有摄像头时，视频能力作为可选项会被省略；若产品声明为必需则拒绝生成（P4）。

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S0 两槽（麦克风、芯片回采），麦克风 24 dB |
| 放音 | ES8311，16 kHz 16 位两槽；功放开启后等 120 ms |
| 视频 | 无：T1 不编摄像头组件（`xiaotai_hal_camera`）、视频编码和彩屏整帧缓冲 |

## 环境与依赖

ESP-IDF 6.1（RISC-V 工具链 esp-15.2.0_20251204）。依赖组件由 `main/idf_component.yml` 钉版本（`esp_codec_dev` 1.6.2、`mqtt` 1.1.0）。SSD1306 驱动是仓库自己的纯 C 零件（`hal/drivers`），不用原厂组件。可选的 TiRTC 用官方组件仓的 ESP-IDF 6.1 库 2.6.3（[`net/rtc/sources.json`](../../../net/rtc/sources.json) 的 `esp32c3-idf6.1`），只取包核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/xmini/c3-v3/board.json`](../../../boards/xmini/c3-v3/board.json) 与[板级说明](../../../boards/xmini/c3-v3/README.md)；接线沿用 2.x 板包的 V3 接线。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)，入口为 [ESP-IDF 共享应用](../../../firmware/esp-idf/app/main/main.c)。[芯片配置](../../../firmware/esp-idf/common/chips/esp32c3/sdkconfig.defaults)启用按需 MQTT 事件载荷与紧凑订阅表。板级接线从清单生成，不带板级钩子。

## 编译

在仓库根目录选择以下一种构建，输出目录须为空或不存在。基础版显式关闭 TiRTC 自动选择：

```sh
python3 tools/build.py --board xmini-c3-v3 --out <构建输出目录> --tirtc-dir=
```

带 TiRTC 时，先取官方库，再生成工程（叠加 `sdkconfig.tirtc`，节拍为 1000 Hz）：

```sh
python3 tools/tirtc_sources.py fetch esp32c3-idf6.1
python3 tools/build.py --board xmini-c3-v3 --out <构建输出目录> --tirtc-dir tirtc-sdk/esp32c3-idf6.1
```

生成工程在 `<构建输出目录>/project`，应用在 `<构建输出目录>/build/xiaotai_app.bin`。链接 TiRTC 不代表能对话，原因见[内存账本](#内存与-flash-账本)。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

### 内存与 Flash 账本

ESP-IDF 6.1.0 干净树、默认构建（无 TiRTC，按体积优化）的链接体积记录（2026-12-18）：

| 项 | 字节 | 说明 |
|---|---|---|
| 静态 DRAM：`.data` + `.bss` | 13 436 + 42 504 = **55 940** | 全部组件合计 |
| IRAM 代码（C3 的 IRAM 与 DRAM 同一块 SRAM） | **50 750** | |
| DRAM 段合计 | 106 690 / 321 296（33.21%） | 剩 214 606 字节给堆、任务栈和 Wi-Fi 运行时 |
| Flash 代码 `.text` | **925 504** | |
| Flash 数据 `.rodata` 等 | **247 598** | |
| 整个镜像 | 1 237 074（`.bin` 0x12e1c0） | 应用槽 0xff0000，用了 7% |
| 其中 3.0 各层（`xiaotai_*`、板包、`main`） | DRAM 22 732，Flash 代码 153 548，Flash 数据 5 283 | 最大的是网络引擎（Flash 36 422）、端口层、共用 L6 应用（DRAM 4 341） |

配网开关对照（ESP-IDF 6.1.1，2026-12-26，不带 TiRTC）：启用热点网页和串口配网后，镜像 1 585 920 字节，DRAM 段占用由 154 236 增至 154 426 字节，链接区剩余 166 870 字节。这个数不包含运行时的热点、网页服务和连接开销，不能当作在线空闲堆。

通讯录默认留 16 个设备和 16 个微信联系人。上限用构建选项 `XIAOTAI_DESK_CONTACTS_MAX` 调整（16～64，两类各算）。业务层不再为每位微信联系人重复存一份旧版拨号信息。

启动 AI 语音时，要看当时可分配的最大连续内存块，不能只看设备在线时的空闲堆总量。使用官方 TiRTC 2.6.3 Mini 的两次早期实板采样中，16 KiB 命令缓冲和 32 KiB SDK 线程栈均分配失败。这些大小仅对应这两次采样。

单色屏只占 1 KB 页缓冲（驱动里）加状态屏 8 行的 RGB565 条带（2 KB，运行时申请），没有整帧彩色缓冲。

## 排查

- 烧完看不到开机日志：控制台在 USB Serial/JTAG 口上，换口或重新插拔后再开串口。
- 日志出现 `hal live prepare failed: <错误码>`：板表没起来，网络、界面和串口命令都不会启动，这时发 AT 命令没有回应。先查 I2C0（SDA GPIO0、SCL GPIO1）的接线和供电：音频芯片 ES8311（地址 0x18 或 0x19）、OLED（0x3c 或 0x3d）任一个不应答都会这样。日志不会列出哪个地址有应答，要用仪器在这两根线上量。
- 串口能看日志、发命令没反应：等日志出现 `interactive console started (active=1)` 再发 `AT+HELP`，它会列出这版固件真有的命令。出现 `interactive console init failed` 时，屏和网络照常，只是没有串口命令。
- 没联网：发 `AT+NET`，`connected=1` 表示已连上，`state=unconfigured` 表示没有保存 Wi-Fi，`provisioning=1` 表示正在配网。
- 屏上下或左右颠倒：板表里的 `mirror_x` / `mirror_y` 按实板再定。
- 运行中内存不足：没有 PSRAM，发 `AT+MEM`，看 `kind=internal` 那行的 `min_free`，它是开机以来内部 RAM 的最低水位。

## 验证状态与已知限制

- rc.4 已编译，待实板验证。语音测试跳过，不能从链接结果判断能否建立会话。
- 编译记录（2026-12-18，ESP-IDF 6.1.0 干净树，不带 TiRTC）：0 编译告警；ES8311、SSD1306、状态面板、原生 Wi-Fi（`esp_wifi_init`）和共用 L6 应用都链接进来，摄像头、JPEG、H.264 和 PSRAM 初始化都没有编入。ESP-IDF 配置阶段另有 5 条它自己的组件校验提示（`esp_wifi` 与 `wpa_supplicant` 互用私有头文件），不是编译告警。
- 较早的共享工程固件曾沿用原 Wi-Fi 和绑定上线，断网后重连。该结果不覆盖 rc.4 的整片安装、显示、按键或首次绑定。
- 早期 TiRTC 2.6.3 固件两次因内存不足无法创建 `rtc_thread`，详见[内存账本](#内存与-flash-账本)。该记录只适用于当时的构建。
- 设备和微信联系人默认各留 16 个，按平台返回的顺序取前面的。没留下的联系人不能从这块板拨出；没留下的设备仍能打进来，来电显示它的设备号。
- 只支持 V3 接线；早期接线（功放在 flash 供电脚上）不支持。
