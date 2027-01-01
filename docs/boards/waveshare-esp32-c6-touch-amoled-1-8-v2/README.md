# 微雪 ESP32-C6-Touch-AMOLED-1.8 V2 · 3.0 共享工程（T1）

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md)

[中文](README.md) · [English](README.en.md)

`waveshare-esp32-c6-touch-amoled-1-8-v2`（`xiaotai_app`）使用独立的 ESP32-C6 主控（16 MB Flash、512 KB 内部 SRAM、无 PSRAM）。请勿选用 P4 板载 C6 的协处理器固件。3.0 正式版见 [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)。

先核对硬件版本。本页只适用**硬件 V2**（CO5300 屏、CST820 触摸）。V1 的屏和触摸控制器不同，V3（PCB 丝印 V1.2）改过部分引脚，都不能用这份固件。各版本的区别见[厂商的硬件版本说明](https://docs.waveshare.net/ESP32-C6-Touch-AMOLED-1.8/)。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin) | 6,108,656 | `7add14cae81e1b9a64ad403b4a6c2f652d8461ce44cc97ea88ccd42d45db7ee7` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 确认开发板与防跨板混刷

> **警示：严禁跨板混刷。** 本板经 ESP32-C6 原生 USB Serial/JTAG 口连接（非唯一板号）。烧录前关闭所有串口监视器，先人工核对为**硬件 V2（CO5300 + CST820）**，并用 `esptool flash-id` / `read-mac` 核对为 **ESP32-C6、16 MB Flash** 与芯片 MAC。

严禁混刷 V1、V3（PCB 丝印 V1.2）、ESP32-P4 板载 C6 协处理器固件或 ESP32-C3/S3 镜像。连不上时，按住 BOOT（GPIO9）再插 USB 进入下载模式。macOS 请选用 `/dev/cu.*` 并在串口工具中关闭自动切换 DTR/RTS。

### 正式版整片安装（命令行与网页烧录）

从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载 `v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin`（6,108,656 字节）。

对照同页 `v3.0.0_SHA256SUMS.txt` 核验 SHA-256（`7add14cae81e1b9a64ad403b4a6c2f652d8461ce44cc97ea88ccd42d45db7ee7`；Windows 用 `Get-FileHash -Algorithm SHA256`，Linux 用 `sha256sum`，macOS 用 `shasum -a 256`）。板型或校验值不符就停止。

**整片包从 `0x0` 写入会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 本板为默认单槽布局（无 `otadata` 与 `ota_0`/`ota_1`，无自动回滚）。写入前先在仓外私有目录备份分区表（`0x8000`，4 KiB）、`nvs`（`0x9000`，24 KiB）与 `phy_init`（`0xf000`，4 KiB）；详见 [USB 备份说明](AT.md#usb)。

以下命令适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `flash-id`、`read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `flash_id`、`read_mac`、`read_flash`、`write_flash`）：

```sh
# 1. 核对芯片/MAC 并备份分区表、NVS 与 phy_init（仅适用默认单槽 esp32c6 布局）
python3 -m esptool --chip esp32c6 -p <串口> flash-id
python3 -m esptool --chip esp32c6 -p <串口> read-mac
python3 -m esptool --chip esp32c6 -p <串口> --after no-reset read-flash 0x8000 0x1000 c6-18-pt.bin
python3 -m esptool --chip esp32c6 -p <串口> --after no-reset read-flash 0x9000 0x6000 c6-18-nvs.bin
python3 -m esptool --chip esp32c6 -p <串口> --after no-reset read-flash 0xf000 0x1000 c6-18-phy.bin

# 2. 校验 SHA-256 后从 0x0 写入整片镜像（不能用应用槽地址 0x10000）
python3 -m esptool --chip esp32c6 -p <串口> write-flash --verify 0x0 v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin
```

也可用桌面 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)完成整片烧录：

1. 在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备** 并选择本板 USB Serial/JTAG 串口，确认识别到 ESP32-C6。
2. 切换至 **本地 BIN**，打开已核验 SHA-256 的 `v3.0.0_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin`。
3. 确认起始地址为 `0x0`，点击 **开始烧录** 并保持 USB 连接直到完成。
4. 重启后打开 115200 8N1 串口日志，核对工程名 `xiaotai_app`，发 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `waveshare-esp32-c6-touch-amoled-1-8-v2` 与版本 `3.0.0`（build 1000）。

本板 `v3.0.0-rc.6` **跳过语音测试**。首次使用先检查显示、触摸、配网和绑定。

### 本地构建后只写应用与分文件烧录

需要保留板上 `nvs` 时，先按上文备份并读回分区表，核对 `nvs` 在 `0x9000`（`0x6000`，24 KiB）、`phy_init` 在 `0xf000`（`0x1000`，4 KiB）、唯一应用槽 `factory` 在 `0x10000`（`0xff0000`）。下列工具只打印命令，布局不符就停止：

```sh
python3 -m esptool --chip esp32c6 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <输出目录>/build --project <输出目录>/project \
    --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# 打印：python -m esptool --chip esp32c6 -p <串口> --before default-reset --after hard-reset write-flash 0x10000 <输出目录>/build/xiaotai_app.bin
```

也可按[编译](#编译)生成工程后，先核对 `flasher_args.json` 确认不覆盖 `nvs`，再执行分文件烧录（写引导程序、分区表和应用，不擦除 `nvs`）：

```sh
idf.py -C <输出目录>/project -B <输出目录>/build -p <串口> flash monitor
```

[分区表](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv)只有一个应用槽 `factory`（`0x10000`），没有 OTA 备用槽，不支持双槽自动回滚；新固件起不来时须接电脑重烧。分区位置与 2.x 固件相同，但旧配置能否直接沿用待实板验证。

## 首次使用

开机后屏幕显示竖屏 LVGL 小钛界面（368×448）。BOOT 键（GPIO9）兼任物理主按键，开机时不要按住 BOOT，否则会进下载模式。板上没存过 Wi-Fi 时显示配网引导，网页配网与串口配网任选一种。

**网页配网**

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

1. 手机连接屏幕所示热点 `XiaoTai-XXXX`，无密码（提示“无互联网”属正常）。
2. 用手机浏览器打开 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi 并提交密码。
3. 设备验证并保存网络后自动重启联网。

**串口配网**

打开 115200 8N1 串口终端，等日志出现控制台就绪后输入一行（无密码网络第二项写 `""`）：

```text
wifi-set "<Wi-Fi 名称>" "<密码>"
```

设备先回 `+NET-WIFI: accepted=1`，随后输出 `+NET-WIFI: provision=verifying`（试连中）、`rejected`（密码或网络名有误）或 `done`（已保存并自动重启）。联网后可发 `AT+NET` 确认 `connected=1`。

**扫码或手动绑定**

联网后，未绑定设备同时展示绑定二维码与六位数字验证码（保留前导零）：

- **扫码绑定**：用手机扫描屏幕二维码，打开 `https://xiaotai.chat/bind/qr/open?code=<6位码>` 按页面提示确认。
- **手动绑定**：在浏览器登录[小钛设备页](https://xiaotai.chat/devices)，进入“添加设备”并输入六位验证码；码过期时使用刷新后的新码。

若无热点，先松开 BOOT 重启，再查[网络状态](../../development/SERIAL_COMMANDS.md)。上述实板流程待实板验证。

### GPIO9 BOOT 主按键交互映射

本板声明单个物理主按键 `main`（GPIO9 / BOOT，低电平按下、内部上拉、去抖 80 ms），与触摸屏互补。完整规约见[小钛交互规约](../../../products/companion/INTERACTION_SPEC.md)。

| 状态 | 操作 | 行为 |
|---|---|---|
| 待机 | 单击 | 唤起 AI 对话（rc.6 跳过语音测试） |
| 待机 / AI 对话中 | 双击 | 快捷语音呼叫首位有效联系人（微信排前、设备排后；空列表时待机弹微信授权二维码） |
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
| 芯片 / 框架 | ESP32-C6（160 MHz）/ **ESP-IDF v6.1.1** |
| 硬件版次与指纹 | 硬件 V2（详情见 [`board-identity.json`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board-identity.json)） |
| 存储 | 16 MB Flash（原理图 XM25QH128D），512 KB 内部 SRAM，无 PSRAM |
| 分区布局 | 默认单槽 [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv)：`nvs` `0x9000`（24 KiB）、`phy_init` `0xf000`（4 KiB）、`factory` `0x10000`（`0xff0000`） |
| 屏幕 / 主题 | 1.8 寸 AMOLED，CO5300（QSPI host 1 @ 40 MHz，SCLK 0、D0–D3 1–4、CS 5，列偏移 `gap_x=16`，4 行条带 `transfer_pixels=1472`，仅开关无调光），竖屏 368×448；LVGL 9.5.0 小钛界面（竖屏带触控优先走 `lcd320` 适配） |
| 触摸 | CST820（共享 I2C0 `0x15` @ 400 kHz，SDA 8 / SCL 7，轮询；INT 15 未占用） |
| IO 扩展 | TCA9554PWR（共享 I2C0 `0x20`）：P4 屏复位、P5 触摸复位（均低有效）、P7 NS4150B 功放使能（高有效）；P3 接 AXP2101 `SYS_OUT`（当前不读） |
| 音频 | ES8311（共享 I2C0 `0x18` @ 400 kHz，I2S0 16 kHz 两槽），单麦、单扬声器，NS4150B 功放由扩展口 P7 控制 |
| 按键 | BOOT（GPIO9，低有效，内部上拉，去抖 80 ms，兼任 `main`）；PWR 由 AXP2101 管理，软件不读 |
| 网络 / 串口 | 片上 Wi-Fi（热点配网与串口配网）/ 原生 USB Serial/JTAG（115200 8N1） |
| 没有 | PSRAM、摄像头、回声消除 |
| 级别 | T1 |

屏幕没有独立背光，只能开关，不能调亮度。板上的姿态传感器、实时时钟、存储卡座和电池电量读取都还没接入。

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S0（MCLK 19、BCLK 20、WS 22、DIN 21、DOUT 23，MCLK 256×，DMA 4×160 帧）两槽总线格式；板上单麦克风（默认增益 24 dB，6 dB 步进 0–30 dB） |
| 放音 | ES8311 DAC，NS4150B 功放由 TCA9554（`0x20`）P7 高有效使能；音量 1–100 映射到 **−46.0～+3.5 dB**（0.5 dB 步进，含 +3.5 dB 功放电平补偿），0 为静音（**−95.5 dB**），以 `hal/drivers/esp-idf/audio_es8311.c` 与 `hal/drivers/es8311/es8311.c` 源码为准 |
| 回声消除（AEC） | 无（`esp32c6` `idf_component.yml` 未引入 `esp-sr`，`BUS_CODEC_AEC` 未启用） |
| 网络音频 | 3.0 默认 G.711 A 律（`alaw` / `g711a`），8 kHz 单声道 |
| 视频 | 无（无摄像头） |

## 环境与依赖

当前工具链固定 **ESP-IDF v6.1.1**（提交 `051e4c4eb20346e043cdd47bc388fde75ff8af63`，RISC-V 工具链 `riscv32-esp-elf-gcc 15.2.0` / `esp-15.2.0_20251204`），详见[单板构建与验证包](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包)。

依赖组件版本钉在[`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32c6/main/idf_component.yml)与[`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32c6/dependencies.lock)：`esp_lcd_co5300` 2.2.0、`esp_codec_dev` 1.6.2、`mqtt` 1.1.0，共享工程另引入 LVGL 9.5.0。

TiRTC 使用官方组件仓的 ESP-IDF 6.1 预编译库 2.6.3（[`net/rtc/sources.json`](../../../net/rtc/sources.json) 的 `esp32c6-idf6.1`，`lib/libTiRTC.a` SHA-256 `a659d6064e546e92fd57232d9a23f870cd4f82b1930d8465df20fff6d2fe3d3f`），契约要求 `newlib`、`CONFIG_FREERTOS_HZ=1000`、`StaticTask_t=336` 字节、`StaticSemaphore_t=84` 字节；只取包核对哈希，不进仓库。

## 原理图与硬件资料

- [厂商原理图](https://files.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-1.8/ESP32-C6-Touch-AMOLED-1.8-Schematic.pdf)，SHA-256 `6bc07ff8bd40298e20f60a6f4f99550f5215f85457504c78bbfb16a348f6b56d`
- [Hardware IR](hardware-ir.json)：逐项写明依据是原理图、2.x 板包，还是两者一致
- 身份元数据：[`board-identity.json`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board-identity.json)
- [板级清单](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json)与[板级说明](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/README.md)

## 开发

硬件改动改板级清单；TCA9554 复位与功放时序改 [`board_hooks.c`](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board_hooks.c)；ESP32-C6 的内存、分区和组件版本改[芯片配置](../../../firmware/esp-idf/common/chips/esp32c6/)。

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)，默认走[共享工程 LVGL 小钛入口](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)。

本板 368×448 带触控在 `app/companion_ui/src/companion_start.c` 中优先选用 `lcd320` 竖屏适配并跳过 `compact` 注册；无 PSRAM，视频画布为可选资源，内存不足时保留基础交互。启动脚（GPIO4/5/8/9）已在 `boards/schema/chips.json` 登记。

## 编译

先激活 ESP-IDF v6.1.1，再在仓库根目录执行。输出目录须为空或不存在：

```sh
python3 tools/tirtc_sources.py fetch esp32c6-idf6.1   # 只需取一次
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32-c6-touch-amoled-1-8-v2 --out <输出目录>
```

应用位于 `<输出目录>/build/xiaotai_app.bin`。取库到 git 忽略的 `tirtc-sdk/esp32c6-idf6.1` 后，构建会自动探测并叠加[`sdkconfig.tirtc`](../../../firmware/esp-idf/common/chips/esp32c6/sdkconfig.tirtc)（切 `CONFIG_LIBC_NEWLIB=y` 与 `CONFIG_FREERTOS_HZ=1000`，对齐 `StaticTask_t=336` 契约）。

库放在别处时用 `--tirtc-dir <目录>` 指定；只编不含 TiRTC 的普通档时请传 `--tirtc-dir ""`（使用空格加空引号，避免 PowerShell 丢弃 `--tirtc-dir=` 的空值）。

## 测试

```sh
python3 tools/tests/test_generate_3_0_config.py -k waveshare_c6
python3 tools/run_3_0_host_tests.py -R "live_screen_portrait|c6_amoled|co5300"
```

### 3.0 内部内存策略与历史静态账本

ESP32-C6 无 PSRAM（512 KB 共享内部 SRAM），`3.0` 主干已落地以下内部内存控制：

- **CO5300 条带与非必需 IRAM 释放**：`board.json` 将 `transfer_pixels` 收敛至 4 行（`1472` 像素，HAL 与 LVGL 双份条带合计 ≤ 6 KiB）；`esp32c6/sdkconfig.defaults` 开启 `-Os`、`CONFIG_SPI_FLASH_ROM_IMPL=y`、`CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=6`，并关闭 `ESP_WIFI_IRAM_OPT`、`ESP_WIFI_RX_IRAM_OPT`、`ESP_WIFI_EXTRA_IRAM_OPT`、`ESP_WIFI_SLP_IRAM_OPT`、`ESP_PHY_IRAM_OPT` 与 `SPI_MASTER_ISR_IN_IRAM`。
- **框架与 MQTT 按需分配**：启用 `CONFIG_XIAOTAI_PORT_MQTT_PAYLOAD_ON_DEMAND=y`、`CONFIG_XIAOTAI_FRAMEWORK_COMPACT_SUBSCRIBERS=y` 与 `CONFIG_XIAOTAI_UI_DRAW_GUARD=y`。
- **AI 突发放音队列**：`core/media/src/pipeline.h` 对无 PSRAM 板卡按 400 ms `BURST_BYTES_INTERNAL` 申请（3,200 个 `uint16_t` 槽位 = **6,400 B / 6.25 KiB**）。
- **通讯录默认上限**：无 PSRAM 默认 `XIAOTAI_DESK_CONTACTS_MAX=16`（设备和微信联系人各 16 个，约占 8.8 KB 静态内存；可调范围 16–64，每增 1 约 +550 B）。

### 历史记录

以下为 2026-12-25 早期构建（ESP-IDF 6.1.1，`-Os`）的链接期静态参考。两列代码基线不同，差值不能全部归因于 TiRTC，也不能直接推断 `v3.0.0-rc.6` 运行余量：

| 项 | 普通档（字节） | 带 TiRTC（字节） | 说明 |
|---|---|---|---|
| 应用镜像 `xiaotai_app.bin` | 1 929 760 | 2 303 248 | 应用分区 `0xff0000`，分别余 88%、86% |
| Flash 代码和只读数据 | 1 832 280 | 2 205 126 | 含中文字库约 230 KB；TiRTC 库 273 800 |
| 内部内存：`.data` + `.bss` | 15 579 + 85 056 = 100 635 | 16 219 + 111 360 = 127 579 | TiRTC 库 2 777，适配层 6 152 |
| 内部内存：放在内存里的代码 | 81 752 | 81 754 | C6 的代码和数据共用同一块内部 SRAM |
| 内部内存合计 | 182 387 / 452 112（40.3%） | 209 333 / 452 112（46.3%） | 分别剩 269 725、242 779 字节给堆、任务栈和 Wi-Fi 运行时 |

这是早期链接期静态数字。发起一次语音会话还需会话任务栈、命令缓冲、采音放音任务栈与 TiRTC 线程开销，联网在线后的实际余量须以实板 `AT+MEM` 为准。

## 排查

- **黑屏**：先看串口启动日志里的初始化错误。屏幕与触摸复位均经 TCA9554（`0x20`）驱动，扩展口不应答时后续外设都起不来。
- **画面左右偏移或边上有杂线**：核对 `gap_x=16`，可见区从控制器第 16 列开始。
- **触摸没反应或坐标异常**：确认实物为 V2（CST820，I2C0 `0x15`）；V1 触摸控制器型号与地址不同。排查时参照 [AT 速查](AT.md) 执行界面诊断命令（AT+UI 核对 368×448 与当前页面，AT+UI PERF 查看刷新耗时及 `+UI-TOUCH` 中的 `failed_reads`、`stack_free`）。
- **没声音**：先核对 TCA9554 `0x20` P7 功放使能及本机音频日志，再分清是音频硬件还是网络问题。
- **新固件起不来**：本板只有一个 `factory` 应用槽（无双槽回退），按住 BOOT（GPIO9）再插 USB 进下载模式重烧。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

- `v3.0.0-rc.6`（build 6）已完成编译与主机验包，**待实板验证**；3.0 候选版**跳过语音测试**，不能据此判断语音会话在当前 3.0 下的可用性。`boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json` 当前保持 `status: bring-up`。
- 本地显式关闭 TiRTC（`--tirtc-dir ""`）时，AI 对话与通话不可接通。无外部内存，记录运行余量时须同时记录最大连续块与内部内存最低水位。
- 3.0 共享工程默认关闭云端在线升级（OTA），本板单槽 `factory` 布局不支持双槽自动回退。
- 设备和微信联系人默认各留 16 个（按平台返回顺序取前 16 个）。未留下的联系人不能从本板拨出；未留下的设备仍可呼入，来电显示其设备号。
- 实板验证须重点核查：冷启动时 GPIO9 上 100 nF 电容对启动模式采样的影响、屏幕四边与熄屏唤回、CST820 触摸方向与连续轮询、联网及界面运行后的 `AT+MEM` 余量，以及芯片硅版次/Flash JEDEC ID/USB VID:PID 回填。
