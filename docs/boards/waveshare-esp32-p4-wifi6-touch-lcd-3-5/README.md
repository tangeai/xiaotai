# 微雪 ESP32-P4 3.5 寸屏（芯片 rev3）· 3.0 共享工程

<a id="微雪-esp32-p4-35-寸屏芯片-rev3--30-基础版"></a>

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md)

[中文](README.md) · [English](README.en.md)

板卡 ID：`waveshare-esp32-p4-wifi6-touch-lcd-3-5`（`xiaotai_app`），适用 P4 rev3.1～3.99、16 MB Flash、32 MB PSRAM、480×320 屏。板载 ESP32-C6 提供 Wi-Fi，需要 ESP-Hosted 3.0.7。3.0 正式版见 [v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)。严禁混用 4.3C 的整片包或升级器。

## 烧录

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin) | 6,816,528 | `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d` |

烧录前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

### 确认开发板与防跨板混刷

> **警示：严禁跨板混刷。** 本板须接标有 **UART / USB TO UART** 的 CH343 串口（不要接 USB OTG）。烧录前请关闭串口监视器，并用 `esptool flash-id` / `read-mac` 核对目标为 **ESP32-P4 rev3.1～3.99、16 MB Flash**。

严禁将 **微雪 P4 4.3C（`waveshare-esp32p4-touch-lcd-43c-v10`，rev1.0～1.99、32 MB Flash、`factory-dual-ota` 与 `c6-factory-updater`）** 的整片包或升级器刷入本板。在 macOS 上请选用对应的 `/dev/cu.*` 设备并关闭终端自动切换 DTR/RTS。

### 正式版整片安装（命令行与网页烧录）

从 [v3.0.0 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) 下载 `v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin`，对照同页 `v3.0.0_SHA256SUMS.txt` 核验 SHA-256（Windows 用 `Get-FileHash -Algorithm SHA256`，Linux 用 `sha256sum`，macOS 用 `shasum -a 256`）。板型或校验值不符就停止。

**整片包从 `0x0` 写入会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 本板为默认单槽布局（无 `otadata` 与 `ota_0`/`ota_1`，无自动回滚）。写入前先在仓外私有目录备份分区表（`0x8000`，4 KiB）、`nvs`（`0x9000`，16 KiB）与 `phy_init`（`0xF000`，4 KiB）；详见 [USB 备份说明](AT.md#usb)。

以下命令适用于 **esptool 5.x**（若使用 **esptool 4.x**，请将 `flash-id`、`read-mac`、`read-flash`、`write-flash` 改为下划线子命令 `flash_id`、`read_mac`、`read_flash`、`write_flash`）：

```sh
# 1. 核对芯片版次/MAC 并备份分区表、NVS 与 phy_init（仅适用默认单槽 esp32p4 布局）
python3 -m esptool --chip esp32p4 -p <串口> flash-id
python3 -m esptool --chip esp32p4 -p <串口> read-mac
python3 -m esptool --chip esp32p4 -p <串口> --after no-reset read-flash 0x8000 0x1000 p4-35-pt.bin
python3 -m esptool --chip esp32p4 -p <串口> --after no-reset read-flash 0x9000 0x4000 p4-35-nvs.bin
python3 -m esptool --chip esp32p4 -p <串口> --after no-reset read-flash 0xf000 0x1000 p4-35-phy.bin

# 2. 校验 SHA-256 后从 0x0 写入整片镜像（不能用应用槽地址 0x10000）
python3 -m esptool --chip esp32p4 -p <串口> write-flash --verify 0x0 v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin
```

也可用桌面 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)完成整片烧录：

1. 在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备** 并选择本板 CH343 串口，确认识别到 ESP32-P4。
2. 切换至 **本地 BIN**，打开已核验 SHA-256 的 `v3.0.0_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin`。
3. 确认起始地址为 `0x0`，点击 **开始烧录** 并保持 USB 连接直到完成。
4. 重启后打开 115200 8N1 串口日志，核对工程名 `xiaotai_app`，发 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `waveshare-esp32-p4-wifi6-touch-lcd-3-5` 与版本 `3.0.0`（build 1000）。

本板的 P4 镜像不会更新板载 C6。若全新板一直没有配网热点，先查[协处理器固件](#协处理器固件)。

### 本地构建后只写应用

备份后从同一串口读回分区表。核对 `nvs` 在 `0x9000`（`0x4000`，16 KiB）、`phy_init` 在 `0xF000`（`0x1000`，4 KiB）、唯一应用槽 `factory` 在 `0x10000`（`0xFF0000`）。工具只打印命令，布局不符就停止。

```sh
python3 -m esptool --chip esp32p4 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project \
    --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# 打印：python -m esptool --chip esp32p4 -p <串口> --before default-reset --after hard-reset write-flash 0x10000 <构建输出目录>/build/xiaotai_app.bin
```

仅在计划只写 `0x10000` 的本地应用时执行（esptool 4.x 请改用 `read_flash` / `write_flash`）。不要整片擦除或刷入全工程文件。

### 首次全量烧录与保留 `nvs` 的开发烧录

整片包会覆盖引导程序、分区表与配置。需要保留旧绑定时，只按上面的开发步骤写应用。老设备可能依赖 `nvs` 中的旧客户端号，整片写入后可能需要重新识别设备。

仅写应用会保留存储区，但启动后仍可能写网络历史。网络引擎只读 2.x 的 `wifi_cfg`，新记录写入 `xiaotai_net`。升级后检查能否自动上线。本板仅有一个 `factory` 应用槽，不支持双槽自动回滚，新固件启动失败时需连接电脑重烧应用。

## 首次使用

板上没存过 Wi-Fi 时，默认的 [LVGL 小钛界面](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)显示“设备配网”。网页配网和串口配网都能用，任选一种。板上 `nvs` 里已有 2.x 固件存的 Wi-Fi 时直接用它联网，不用再配。

**网页配网**

配网热点就绪时，设备会播放本地语音提示。扫码仅用于联网后的设备绑定或联系人授权，详见[首次体验](../../../README.md#首次体验)。

1. 手机连接屏幕上显示的热点 `XiaoTai-XXXX`，没有密码（提示“无互联网”属正常）。
2. 用手机浏览器打开 `http://192.168.6.1`，选择 2.4 GHz Wi-Fi 并提交密码。
3. 设备验证并保存网络后自动重启联网。

**串口配网**

用串口终端打开板子的 CH343 串口（115200 8N1），等日志出现 `interactive console started (active=1)`，再输入一行：

```text
wifi-set "<Wi-Fi 名称>" "<密码>"
```

没有密码的网络第二项写 `""`。设备先回 `+NET-WIFI: accepted=1`，表示收到了；之后报进度：

| 日志 | 意思 |
|---|---|
| `+NET-WIFI: provision=verifying` | 正在试连 |
| `+NET-WIFI: provision=rejected` | 没连上，核对名称和密码后重发 |
| `+NET-WIFI: provision=done` | 已保存，设备自动重启 |

发 `AT+NET` 可以随时查网络，`connected=1` 表示已连上。已经联网的板想换 Wi-Fi，也用 `wifi-set`。

**扫码或手动绑定**

联网后，尚未绑定的设备同时展示绑定二维码与六位数字验证码（保留前导零）。

- **扫码绑定**：用手机扫描屏幕二维码，打开 `https://xiaotai.chat/bind/qr/open?code=<6位码>` 按页面提示确认。
- **手动绑定**：在浏览器登录[小钛设备页](https://xiaotai.chat/devices)，进入“添加设备”并输入屏幕上的六位验证码；码过期时使用刷新后的新码。

绑定成功后自动进入首页。AI 对话、通话与实时查看需要构建时带上 TiRTC。

### GPIO35 主按键交互映射

本板声明单个物理主按键 `main`（GPIO35，低电平按下、内部上拉、去抖 50 ms），与触摸屏正交互补。完整规约见[小钛交互规约](../../../products/companion/INTERACTION_SPEC.md)。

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
| 芯片 / 框架 | ESP32-P4（rev3.1～3.99，rev3.2 实测，400 MHz）/ **ESP-IDF v6.1.1** |
| 硬件版次与指纹 | rev3（实测指纹见 [`board-identity.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json)） |
| 存储 | 16 MiB QIO Flash / 32 MiB 十六线 PSRAM（200 MHz） |
| 分区布局 | 默认单槽 [`partitions.csv`](../../../firmware/esp-idf/common/chips/esp32p4/partitions.csv)：`nvs` `0x9000`（16 KiB）、`phy_init` `0xF000`（4 KiB）、`factory` `0x10000`（`0xFF0000`） |
| 屏幕 / 主题 | 480×320 横屏彩色 LCD（ST7796，SPI2 @ 80 MHz，PWM 背光 GPIO28）/ LVGL `lcd480` 主题 |
| 触摸 | FT5x06（共享 I2C1 `0x38`，复位 GPIO29，实测芯片 `0x64` / 厂商 `0x11`） |
| 音频 | ES8311（I2C1 `0x18` @ 100 kHz，I2S1 全双工 16 kHz，功放使能 GPIO53 高有效） |
| 摄像头 | OV5647（MIPI CSI 2 线 RAW10，1280×960 @ 45 fps，SCCB `0x36`），P4 H.264 硬件编码 |
| 按键 | 一个物理主按键 `main`（GPIO35，低电平按下，内部上拉，去抖 50 ms） |
| 网络 / 串口 | 板载 ESP32-C6 协处理器（SDIO 4 线 40 MHz，ESP-Hosted 3.0.7）/ CH343 UART0（115200 8N1） |
| 级别 | T3（彩屏 + 音频 + H.264 摄像头） |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S1（MCLK 13、BCLK 12、WS 10、DIN 11、DOUT 9，MCLK 为采样率 256 倍，DMA 6×240 帧），共享 I2C1（地址 `0x18`，100 kHz）；采集双声道：第 0 路麦克风（默认增益 30 dB，6 dB 步进 0–30 dB），第 1 路回采播放参考给 AEC |
| 放音 | ES8311 DAC，扬声器功放使能 GPIO53（高电平开，开后等 120 ms，开机默认关）；音量 1–100 映射到 **−46.0～+3.5 dB**（按 0.5 dB 步进，含 +3.5 dB 功放电平补偿），0 为静音（**−95.5 dB**），以 `hal/drivers/esp-idf/audio_es8311.c` 与 `hal/drivers/es8311/es8311.c` 源码为准 |
| 回声消除（AEC） | `esp-sr` 2.6.1（`port/esp-idf/audio_aec_sr.c`），ESP32-P4 启用 **`AEC_MODE_FD_HIGH_PERF`**、`AEC_NLP_LEVEL_AGGR`、`filter_length=4`（16 kHz / 512 样本 32 ms 块），前置 100 Hz 二阶巴特沃斯双通道匹配高通滤波（HPF）；AEC 实例与滤波工作区分配在**外部 32 MiB 十六线 PSRAM（`mem=external`）**（内部 SRAM 路径仅面向 ESP32-S3 Quad PSRAM 板卡启用） |
| 网络音频 | 3.0 默认网络音频为 G.711 A 律（`alaw` / `g711a`），8 kHz 单声道 |
| 内存水位策略 | 32 MiB 十六线 PSRAM（200 MHz）承载通用 `malloc >= 64 B`、lwIP/Wi-Fi 缓冲、NVS 缓存、mbedTLS、AEC 与摄像头帧缓冲；L2 Cache 256 KiB，内部 DMA 池预留 128 KiB（`CONFIG_SPIRAM_MALLOC_RESERVE_INTERNAL=131072`），SDIO 收发队列各限制为 10 |
| 摄像头与编码 | OV5647 走 MIPI CSI（2 线 RAW10，1280×960 合并像素 45 fps），配置走共享 I2C1（地址 `0x36`，100 kHz，读 `0x300A`/`0x300B` 得 `0x5647`）；P4 ISP 转 YUV420（每帧 1,843,200 字节，3 块缓冲放 PSRAM），安装旋转 `rotation=3`（顺时针 270°），开流写 3 个防闪烁寄存器（`0x3A00`/`0x3C00`/`0x3C01`），采用 P4 硬件 H.264 编码（`esp_h264` 1.4.1） |

## 环境与依赖

板表 `sdk.version` 声明 ESP-IDF 6.1 系列，当前工具链固定 **ESP-IDF v6.1.1**（提交 `051e4c4eb20346e043cdd47bc388fde75ff8af63`，RISC-V 工具链 `riscv32-esp-elf-gcc 15.2.0` / `esp-15.2.0_20251204`），详见[单板构建与验证包](../../../firmware/esp-idf/common/chips/README.md#单板构建与验证包)。

端口的 ESP-IDF 实现必须带上 `port/esp-idf/cache_arbiter.c`：6.1 把 P4 共享的 L1 数据缓存仲裁设成会活锁的模式，不改回轮询，开机可能停在访问异常。

Wi-Fi 走板上 ESP32-C6 协处理器：ESP-Hosted 3.0.7 经 SDIO（4 线，40 MHz；CLK 18、CMD 19、D0～D3 14～17，协处理器复位 GPIO54 低有效），主机侧用 `esp_wifi_remote` 1.6.5 调 Wi-Fi。ESP-Hosted 在编译时打两个补丁（读协处理器真实应用描述；P4 SDIO 流式接收的缓冲），补丁打在构建目录里的副本上，组件库原样不动。协处理器须运行与 ESP-Hosted 3.0.7 协议一致的 `eh_cp_wifi_sta` 固件；本板当前只读其身份，不自动写它（`provisioning: manual`）。

依赖组件由 [`idf_component.yml`](../../../firmware/esp-idf/common/chips/esp32p4/main/idf_component.yml) 与 [`dependencies.lock`](../../../firmware/esp-idf/common/chips/esp32p4/dependencies.lock) 钉版本：

- 显示、音频与视频：`esp_lcd_st7796` 1.5.0、`esp_codec_dev` 1.6.2、`esp_video` 2.6.0（含 `esp_cam_sensor` 2.7.0、`esp_ipa` 2.5.0、`esp_sccb_intf` 1.0.0）、`esp_h264` 1.4.1。
- 网络、语音与界面：`esp_hosted` 3.0.7、`esp_wifi_remote` 1.6.5、`mqtt` 1.1.0、`esp-sr` 2.6.1（`esp-dl` 锁定 `>=3.3.12,<3.3.16`，实锁 3.3.15）、LVGL 9.5.0。

TiRTC 3.0 官方预编译组件由 [`net/rtc/sources.json`](../../../net/rtc/sources.json) 登记（`esp32p4-idf6.1`，2.6.3，`lib/libTiRTC.a` SHA-256 `b2340c660f902667acebda28b0f9216f7ae4482ca7f1d8019b14e8b6bbd2fff5`），只从官方组件仓拉取并校验哈希，不入仓库。

## 原理图与硬件资料

- 硬件事实：[`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json)
- 实测硬件指纹：[`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json`](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board-identity.json)
- 接线清单：[板级说明](../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/README.md)；原理图以微雪官方发布的资料为准。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)；工程是各板共用的 [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt)，P4 的依赖版本、分区表和 `sdkconfig` 默认值在 [`firmware/esp-idf/common/chips/esp32p4`](../../../firmware/esp-idf/common/chips/README.md)。

启动入口是各板共用的 `xiaotai_esp_app_start()`（详见[共用应用说明](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)），本板没有单独的板级钩子。日志和串口命令都走 UART0（CH343，115200 8N1），出现 `interactive console started (active=1)` 后可发 `AT+HELP` 查看当前固件命令。

当前小钛界面在 `app/companion_ui`（480×320 横屏匹配 `lcd480` 主题）。通话、房间和 AI 会话在 `core/live`，登录与绑定装配见 `core/cloud`。早期状态面板样例的自检日志不适用于这套应用。

改了 `board.json` 不用手工重新生成：每次构建都从清单生成板表、Hosted 配置和 P4 默认配置，放在构建输出目录的 `project/generated/`。

## 编译

```sh
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1   # 只需取一次
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32-p4-wifi6-touch-lcd-3-5 --out <构建输出目录>
```

`<构建输出目录>` 须为空或不存在。工程生成在它的 `project/`，编译产物在 `build/`，应用文件是 `build/xiaotai_app.bin`。

第一条把 TiRTC 官方库取到 `tirtc-sdk/esp32p4-idf6.1`，构建时自动探测并叠加 `sdkconfig.tirtc`（切换 `CONFIG_LIBC_NEWLIB=y` 与 `CONFIG_FREERTOS_HZ=1000`）。不取库也能编译，但会打印 `WARNING` 且产物不含 AI 对话、通话与实时查看能力。

库放在别处时用 `--tirtc-dir <目录>` 指定；只编本地功能、显式关闭 TiRTC 时请传 `--tirtc-dir ""`（使用空格加空引号，避免 PowerShell 丢弃 `--tirtc-dir=` 的空值）。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

## 排查

- **开机出现 `hal live prepare failed: <错误码>`**：板表没起来，网络、界面和串口命令都不会启动。
- **全新板一直没有网或热点**：先查[协处理器固件](#协处理器固件)；已能进串口时用 `AT+COMPANION` / `AT+COMPANION LIVE` 核对 `project=eh_cp_wifi_sta` 与 `protocol=3.0.7`，并用 `AT+NET DIAG` 查看连接、地址与断线统计。
- **新固件起不来**：本板只有一个 `factory` 应用槽（无 `otadata` / `ota_0`），不会自动退回上一版，要接电脑通过 CH343 串口重烧应用或整片镜像。
- **触摸无响应或坐标异常**：`board.json` 已固定 `touch_mirror_y: true`、`touch_swap_xy: true`（FT5x06，I2C1 `0x38`，复位 GPIO29）。排查时核对 I2C1 接线与供电，参照 [AT 速查](AT.md) 执行界面诊断命令（AT+UI 查看当前页面与 480×320 分辨率、AT+UI PERF 查看刷新耗时与 `+UI-TOUCH` 中的 `failed_reads`、`stack_free`）。
- **开机停在 `Store access fault` 或 `Load access fault`、地址看着正常**：检查 `cache_arbiter.c` 是否编进去了（`l1_dcache_round_robin` 在不在符号表里）。
- **编译报引导程序太大**：`sdkconfig.defaults` 里的引导程序日志级别要保持 warning（`CONFIG_BOOTLOADER_LOG_LEVEL_WARN=y`）。

### 协处理器固件

全新板卡如果一直停在启动页、手机搜不到配网热点，先看串口日志。ESP-Hosted 可能提示版本不兼容（例如 C6 报 `0.0.0`，P4 需要 `3.0.7`），也可能出现 `fault=2`。后者表示网络准备阶段不支持当前配置，不是 Wi-Fi 密码错误。仅凭这两个数值不能确定 C6 能否升级。已经能正常联网的板卡不用刷过渡包。

> [!CAUTION]
> **严禁把微雪 P4 4.3C 的 `c6-factory-updater` 或整片包刷入本板。**
> 4.3C 的双槽镜像适用 P4 rev1.0～1.99，按 32 MB Flash 布局，升级器要从两个 OTA 槽中的 `ota_0` 启动产品应用。本板镜像适用 P4 rev3.1～3.99，16 MB Flash 只有一个 `factory` 应用槽，没有 `ota_0`。

#### 全新板卡过渡升级：从出厂协议到 ESP-Hosted 3.0.7

**仅限全新板卡或允许清空用户数据的板卡。** 两次写入整片包都会覆盖 P4 的引导程序、分区表和 `nvs`，即使不另行擦除也会丢失 Wi-Fi、绑定和设置。需要保留数据、设备受保护或上次升级结果不明时，先停止操作。

先下载这两个官方 Release 整片包，逐个核对 SHA-256。任一不符都不要烧录。

- 过渡包：[v0.5.5_waveshare-esp32p4-3.5_merged.bin](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.5/v0.5.5_waveshare-esp32p4-3.5_merged.bin)（[校验清单](https://github.com/tangeai/xiaotai-esp32/releases/download/v0.5.5/SHA256SUMS.txt)）
  - SHA-256：`3a8cf0e6ccc7e80b0fbb0b2dc5749ae3b7827d7ee2a4c8de31d41e1365415378`
- 回刷包用[本板 v3.0.0 整片包](#正式版整片安装命令行与网页烧录)，SHA-256 为 `ca707c13364599042b789e5dd42b514a7e539e00508cb18294d2f15e7acb323d`（请以同页 `v3.0.0_SHA256SUMS.txt` 为准）。

1. **刷入过渡包。** 接标有 UART / USB TO UART 的 Type-C 口，不接 USB OTG 口。关闭串口监视器，用 esptool 的 `flash-id`（4.x 为 `flash_id`）确认目标为 ESP32-P4 rev3.1～3.99、Flash 为 16 MB。确认无误后，从 `0x0` 写入 `v0.5.5` 整片包，不是从应用槽地址 `0x10000` 写入。无需单独下载或烧录 C6 固件。
2. **等自动升级并核对版本。** 保持供电，通过串口（115200）观察启动日志。过渡包识别出支持的旧协议后，会通过 SDIO 更新板载 C6 并自动重启。期间不要按键、断电或再次烧录，也不用配网或绑定。重启后查找 `firmware 3.0.7-xiaotai.5 verified after activation; no update`，或发 `AT+COMPANION`，确认返回 `project=eh_cp_wifi_sta`、`version=3.0.7-xiaotai.5`、`protocol=3.0.7` 和 `OK`。只看到升级进度或热点不算成功。

   **无法确认版本就停在这一步。** 如果提示 `no update path`、`write result uncertain`、`an earlier update is unconfirmed` 或反复重启，保留脱敏后的完整启动日志，请维护者排查。不要反复刷整片包清除升级记录。

3. **确认 C6 版本后再刷回 3.0。** 关闭串口监视器，从同一个 P4 口、同一地址 `0x0` 写入 `v3.0.0` 整片包。重启后确认 P4 运行的是该版本，ESP-Hosted 两端协议均为 `3.0.7`。按[首次使用](#首次使用)用手机连接热点、打开配网页并提交 Wi-Fi 信息。设备重启后发 `AT+NET`，确认 `connected=1`，再断电重启复查。若 C6 版本正确但仍无热点，单独排查配网，不要重刷 C6。

**待实板验证**。上述过渡步骤适用于出厂协议不兼容的情况。出现升级结果不明、界面停在启动页等现象时，先保存脱敏日志。

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

- `v3.0.0-rc.6`（build 6）已完成编译与主机验包，**待实板验证**。快速接挂仍有复位风险（详见 [#804](https://github.com/tangeai/xiaotai/issues/804)）。前置提交 `49eda131` 的两项专项测试通过，仅覆盖该提交。
- 3.0 共享工程默认关闭云端在线升级（OTA），本板为单槽 `factory` 布局不支持双槽回滚，`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json` 当前保持 `status: bring-up`，待全量实板验收闭环后再切换状态。
- TiRTC：构建时的选库规则见[编译](#编译)。

### 已实板验证

测的是 `44036bb1`（[#455](https://github.com/tangeai/xiaotai/pull/455) 合入前的最后一个提交，芯片 rev3.2），带 TiRTC 2.6.3，只把服务地址换成测试环境。只写了应用槽，没有写引导程序和分区表。时间都从复位算起。

- **启动**：2.0 秒出第一帧，480×320，送屏出错 0 次，串口出错 0 次。
- **联网和绑定**：原来的 Wi-Fi 和绑定都在。第一次启动 7.3 秒连上网，10.4 秒上线。软复位 5 次都自己上线，用时 9.1 到 12.5 秒。
- **内部内存**：联网后两分钟空闲 227591 字节，最大连续块 112640 字节，开机以来最低 152932 字节。
- **协处理器**：ESP32-C6 的协议版本是 3.0.7。

### 待实板验证

要人在场：

- 屏幕颜色和方向，手指触摸，GPIO35 主按键。
- 和小钛说话、喇叭声音与底噪、ES8311 音量与外部 PSRAM AEC 双讲表现、摄像头画面与旋转方向、设备和微信通话。
- 网页配网、串口配网和扫码绑定。热点由 ESP32-C6 协处理器开出，要在板上确认手机能搜到、能打开网页。
- 真断电冷启动与 `v3.0.0-rc.6` 全量实板回归。

要另做准备：

- 登录默认服务地址。
- 这次编出的引导程序和分区表。
- 全新板的 ESP32-C6 过渡升级，见上面“协处理器固件”。
- 长时间运行。
- `44036bb1` 之后合入的改动（含摄像头组件 `esp_video` 2.6.0 与后续 `v3.0.0-rc.6` 修复）。

### 早期固件的记录

2026-12-16 至 17 日的 rev3.2 开发固件只写应用槽，启动自测使用样例信令和联系人。其结果不覆盖真实云端登录、整片写入或冷启动。复查联网问题时先核对协处理器版本，再按[首次使用](#首次使用)配网并记录 `AT+NET` 结果。升级结果不明时停止写入并保存脱敏启动日志。
