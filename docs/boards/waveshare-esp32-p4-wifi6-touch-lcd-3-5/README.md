# 微雪 ESP32-P4 3.5 寸屏（芯片 rev3）· 3.0 共享工程

<a id="微雪-esp32-p4-35-寸屏芯片-rev3--30-基础版"></a>

[3.0 AT 速查与 USB 备份](AT.md) · [ESP32 与 BK7258 串口命令](../../development/SERIAL_COMMANDS.md)

[返回开发板目录](../README.md)

[中文](README.md) · [English](README.en.md)

板卡 ID：`waveshare-esp32-p4-wifi6-touch-lcd-3-5`（`xiaotai_app`），适用 P4 rev3.1～3.99、16 MB Flash、32 MB PSRAM、480×320 屏。板载 ESP32-C6 提供 Wi-Fi，需要 ESP-Hosted 3.0.7。当前 3.0 候选版见 [v3.0.0-rc.6](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.6)。严禁混用 4.3C 的整片包或升级器。

## 烧录

### 确认开发板与防跨板混刷

> **警示：严禁跨板混刷。** 本板须接标有 **UART / USB TO UART** 的 CH343 串口（不要接 USB OTG）。烧录前请关闭串口监视器，并用 `esptool flash-id` / `read-mac` 核对目标为 **ESP32-P4 rev3.1～3.99、16 MB Flash**。

严禁将 **微雪 P4 4.3C（`waveshare-esp32p4-touch-lcd-43c-v10`，rev1.0～1.99、32 MB Flash、`factory-dual-ota` 与 `c6-factory-updater`）** 的整片包或升级器刷入本板。在 macOS 上请选用对应的 `/dev/cu.*` 设备并关闭终端自动切换 DTR/RTS。

### 候选版整片安装（命令行与网页烧录）

从 [v3.0.0-rc.6 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.6) 下载 `v3.0.0-rc.6_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin`，对照同页 `v3.0.0-rc.6_SHA256SUMS.txt` 核验 SHA-256（Windows 用 `Get-FileHash -Algorithm SHA256`，Linux 用 `sha256sum`，macOS 用 `shasum -a 256`）。板型或校验值不符就停止。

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
python3 -m esptool --chip esp32p4 -p <串口> write-flash --verify 0x0 v3.0.0-rc.6_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin
```

也可用桌面 Chrome 或 Edge 打开[小钛网页烧录工具](https://xiaotai.chat/web-flasher/)完成整片烧录：

1. 在 **芯片平台** 选择 **乐鑫 Espressif（ESP32 系列）**，点击 **连接设备** 并选择本板 CH343 串口，确认识别到 ESP32-P4。
2. 切换至 **本地 BIN**，打开已核验 SHA-256 的 `v3.0.0-rc.6_waveshare-esp32-p4-wifi6-touch-lcd-3-5_merged.bin`。
3. 确认起始地址为 `0x0`，点击 **开始烧录** 并保持 USB 连接直到完成。
4. 重启后打开 115200 8N1 串口日志，核对工程名 `xiaotai_app`，发 `AT+HELP` 与 `AT+VERSION` 核对板卡 ID `waveshare-esp32-p4-wifi6-touch-lcd-3-5` 与版本 `3.0.0-rc.6`（build 6）。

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

板上没存过 Wi-Fi 时，默认的 [LVGL 伴侣界面](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)显示“设备配网”。网页配网和串口配网都能用，任选一种。板上 `nvs` 里已有 2.x 固件存的 Wi-Fi 时直接用它联网，不用再配。

**网页配网**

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
| 待机 | 按住 3 s–10 s 松手 | 触发重新配网（保留绑定） |
| 待机 | 按住满 10 s | 触发恢复出厂独立救援 |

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
- 回刷包用[本板 v3.0.0-rc.6 整片包](#候选版整片安装命令行与网页烧录)，SHA-256 为 `9032fbcaf8563d073107066c1f16565e591db62fb9e5c0963a0f8968789bf85c`（请以同页 `v3.0.0-rc.6_SHA256SUMS.txt` 为准）。

1. **刷入过渡包。** 接标有 UART / USB TO UART 的 Type-C 口，不接 USB OTG 口。关闭串口监视器，用 esptool 的 `flash-id`（4.x 为 `flash_id`）确认目标为 ESP32-P4 rev3.1～3.99、Flash 为 16 MB。确认无误后，从 `0x0` 写入 `v0.5.5` 整片包，不是从应用槽地址 `0x10000` 写入。无需单独下载或烧录 C6 固件。
2. **等自动升级并核对版本。** 保持供电，通过串口（115200）观察启动日志。过渡包识别出支持的旧协议后，会通过 SDIO 更新板载 C6 并自动重启。期间不要按键、断电或再次烧录，也不用配网或绑定。重启后查找 `firmware 3.0.7-xiaotai.5 verified after activation; no update`，或发 `AT+COMPANION`，确认返回 `project=eh_cp_wifi_sta`、`version=3.0.7-xiaotai.5`、`protocol=3.0.7` 和 `OK`。只看到升级进度或热点不算成功。

   **无法确认版本就停在这一步。** 如果提示 `no update path`、`write result uncertain`、`an earlier update is unconfirmed` 或反复重启，保留脱敏后的完整启动日志，请维护者排查。不要反复刷整片包清除升级记录。

3. **确认 C6 版本后再刷回 3.0。** 关闭串口监视器，从同一个 P4 口、同一地址 `0x0` 写入 `v3.0.0-rc.6` 整片包。重启后确认 P4 运行的是该版本，ESP-Hosted 两端协议均为 `3.0.7`。按[首次使用](#首次使用)用手机连接热点、打开配网页并提交 Wi-Fi 信息。设备重启后发 `AT+NET`，确认 `connected=1`，再断电重启复查。若 C6 版本正确但仍无热点，单独排查配网，不要重刷 C6。

**待实板验证**。上述过渡步骤适用于出厂协议不兼容的情况。出现升级结果不明、界面停在启动页等现象时，先保存脱敏日志。

## 验证状态与已知限制

- `v3.0.0-rc.6`（build 6）已完成编译与主机验包，**待实板验证**。快速接挂仍有复位风险（详见 [#804](https://github.com/tangeai/xiaotai/issues/804)）。前置提交 `49eda131` 的两项专项测试通过，仅覆盖该提交。
- 3.0 共享工程默认关闭云端在线升级（OTA），本板为单槽 `factory` 布局不支持双槽回滚，`boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json` 当前保持 `status: bring-up`，待全量实板验收闭环后再切换状态。
- TiRTC：构建时的选库规则见[编译](#编译)，下方早期固件第十四版的记录仅对应当时的构建。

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

- 下面从“实板（2026-12-16）”到“第十八版固件”都是当时固件的记录。里面的开机自测、测试画面、状态面板、各项 `check` 日志和“联网一次后断开”，现在的固件都没有了。
- 实板（2026-12-16，芯片 rev3.2）：
  - 固件：ESP-IDF 6.1.0 干净编译，0 告警，0 个 TiRTC 符号；应用 257552 字节（0x3ee10，不到 `factory` 槽的 2%），SHA-256 `71263853c262592f917d8aff01de4ccb84c51df743a25586f57729a41f1fcee7`。
  - 烧写：只擦写 0x10000–0x4efff，写入后哈希校验一致。写前写后（中间没有开机）分段 MD5 一致：引导程序区 0x0–0x8000、分区表、`nvs`、`phy_init`；只有应用槽变了，且等于镜像。
  - 开机：复位 3 次，3/3 正常启动，没有访问异常，没有错误或警告日志；启动日志认出 32 MB PSRAM。每次的串口摘要都是：

    ```text
    hal init 0x0: waveshare-esp32-p4-wifi6-touch-lcd-3-5 rev rev3 (ESP32-P4-WIFI6-Touch-LCD-3.5, ESP32-P4)
    product needs 0x1d: not met, missing 0x1d
    PASS：10/10 步符合预期
    xiaotai 3.0 basic self-test: 10/10
    ```

    `missing 0x1d` 是预期结果：音频输入、音频输出、屏和触摸的驱动还没接入板表（后几版固件已补上，见下文）。
  - 复位方式是经串口的 EN 复位，没有拔电冷启动。
- 屏与触摸（2026-12-16，第二版固件）：
  - 驱动：`hal/drivers` 的 ST7796（SPI，80 MHz，用 Espressif 的 `esp_lcd_st7796` 1.5.0）+ FT5x06 系触摸（I2C 直读寄存器）+ PWM 背光；对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，373888 字节，SHA-256 `f0d0a3362ba4c2fc9aeef8cbe2edf2b28c3c5b16cf31532b290ccf34a91cb75e`。烧写只改了应用槽：分段 MD5 写前写后对比，引导程序、分区表、`nvs`、`phy_init` 都没变。
  - 复位 3 次，3/3 正常启动；每次都是：I2C 总线上应答 4 个器件（含触摸 0x38）；屏打开 0 错误（447 ms）；整帧 8 个条带 79 ms 发完，0 次超时；背光 100% 设置成功；触摸控制器读到芯片 0x64、厂商 0x11，轮询 0 错误；能力缺口从 0x1d 降到 0x05（只剩音频输入、输出）；`self-test: 10/10`；错误/警告日志 0 条，异常 0 次。
  - 内存（自测后）：内部 RAM 空闲 424431 字节、最低 228412 字节；PSRAM 空闲约 32 MB。分配失败计数的钩子要等原生启动接管后才装，这一版读数恒为 0，不能当证据。
  - 画面靠串口日志确认提交成功，没有人工目视检查颜色和方向；触摸只做了无人触摸时的轮询，没有实际按压测试。
- 音频（2026-12-17，第三版固件）：
  - 驱动：`hal/drivers` 的 ES8311（用 Espressif 的 `esp_codec_dev` 1.6.2 配置编解码器，I2C 走共享总线；采样直接经 I2S 通道读写，读写都有 100 ms 上限）。播放通道做时钟主机，采集通道作同一控制器的从机，组成全双工。对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，446704 字节，SHA-256 `742d7983bb159df580faebdfe63fb5e0cb13bbb7ce9d6d138ed9bb8332327e3a`。烧写只改了应用槽：分段 MD5 写前写后对比，引导程序、分区表、`nvs`、`phy_init` 都没变。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x1d: met, missing 0x0`（音频输入、输出、屏、触摸都齐了）；屏检查 0 失败；音频打开 0 错误（56 ms）；丢掉 100 ms 起始暂态后采集 405 ms（6480 帧），0 次读错误、采集期间 0 次溢出；麦克风声道 RMS 146～150、峰峰值 576～613（安静房间里的本底噪声，不是全零）；回采声道全零，符合预期（扬声器没放内容）；功放关着写 14 块静音（每块 240 帧，共 121 ms），0 次写错误、写入期间 0 次欠载；`self-test: 10/10`；错误/警告日志 0 条，异常 0 次。
  - 内存（自测后）：内部 RAM 空闲 422235 字节、最低 219320 字节；PSRAM 空闲约 32 MB。分配失败计数同上，读数不能当证据。
  - 没做的：没有对着麦克风说话比较声级，没有开功放放测试音听声音，回采声道没有在放音时核对；回声耦合没测（`echo_coupling_db` 报未知）。
  - 计数口径：播放通道和采集共用时钟，没写数据的空转也记欠载（开机到自检结束共 29 次，采集打开到首次读取之间共 3～4 次溢出），所以自检只统计“正在读/写的那段时间”的增量。
- 网络（2026-12-17，第四版固件）：
  - 驱动：`hal/drivers/hosted`（组件 `xiaotai_hal_hosted`）实现 3.0 网络零件 `xiaotai_network_t`（类型 `WIFI_COPROCESSOR`）：`prepare()` 等 ESP-Hosted 开机建好链路，再读协处理器的应用描述和协议版本；`coprocessor_info()` 返回它们。对外头文件只有纯 C 的配置结构；固件升级这一版不提供（`coprocessor_update` 为空）。
  - 联网检查在固件工程里（`main/wifi_check.c`）：Wi-Fi 配置只放内存；凭据经端口的键值存储只读读出（与 2.x 同一格式）；只做 DHCP，拿到地址就断开，不连任何业务服务。日志不打印网络名、地址和硬件地址。
  - 固件：0 告警，829792 字节，SHA-256 `b650cde3c85e472e11a9ccf4c75bc39419a361b182af2a5cc153dd267e999b75`，0 个 TiRTC 符号。烧写只改了应用槽；另外在 3 次开机联网之后再读一次分段 MD5，`nvs` 与写前一字不差（开机读凭据、联网都没有写 `nvs`）。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x21d: met, missing 0x0`（加上了网络）；屏、音频检查都是 0 失败，麦克风 RMS 149～255；C6 协处理器握手通过（`prepare` 555 ms），读到协处理器固件 `eh_cp_wifi_sta` 3.0.7（基于 ESP-IDF v5.5.4，Hosted 协议 3.0.7，与主机一致）；被动扫描 1.7 s 扫到 3～4 个接入点；Wi-Fi 连网获取 IP 成功（关联约 2.9 s，DHCP 地址约 3.9 s）；`self-test: 10/10`；异常 0 次。
  - 日志：每次开机 1 条警告、0 条错误。这条警告是 ESP-Hosted 正常启动时自己打的“用 GPIO54 复位协处理器”，不是故障，如实保留没有屏蔽。
  - 内存（联网检查后）：内部 RAM 空闲 360351～360507 字节、最低 158092 字节（比第三版少约 61 KB，是 ESP-Hosted 和网络栈的常驻开销）；PSRAM 空闲约 32 MB。
  - 没做的：没有长时间在线、断线重连和吞吐测试；没有走 3.0 网络引擎（`net/`）的重试、配网和存储，联网检查是固件工程里的一次性检查；协处理器固件升级没接。
- 摄像头与按键（2026-12-17，第五版固件）：
  - 驱动：`hal/drivers/camera`（组件 `xiaotai_hal_camera`，只有带 MIPI CSI 摄像头的板才引入 `esp_video`）实现 3.0 摄像头零件：上电时起视频设备并核对传感器 ID，打开时用应用自己分配的缓冲开流（3 块，按缓存行对齐放 PSRAM），借帧只拿最新一帧、旧帧放回并记为跳过。按键驱动在 `hal/drivers` 的 `button_gpio`。对外头文件只有纯 C 的配置结构。
  - 固件：0 告警，1054960 字节，SHA-256 `d79535226bce297a33cf6c0c5f9fb67fad0471ae894961ff25de20f3b26e98b3`，0 个 TiRTC 符号。烧写只改了应用槽；3 次开机后再读分段 MD5，`nvs` 与写前一字不差。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `product needs 0x33d: met, missing 0x0`（加上了按键和摄像头）；屏、音频检查 0 失败；摄像头上电 61 ms、打开 4 ms，3 s 内取到 3/3 帧（共 279 ms），每帧 1280×960、1843200 字节，字节值最小 2、最大 131～134、均值 48～49、非零占 100%（不是全黑或全零），0 次跳帧、0 次错误；关闭和下电都成功。
  - 按键打开 0 错误，空闲电平 1（低电平按下，符合预期），200 ms 无人按时 0 个事件；C6 握手和 Wi-Fi 联网照旧成功（3 次都是第 1 次尝试就拿到地址）；`self-test: 10/10`；0 条错误日志，异常 0 次，每次开机仍只有那 1 条 ESP-Hosted 复位协处理器的警告。
  - 内存（联网检查后）：内部 RAM 空闲 344451～344607 字节、最低 151452 字节；PSRAM 空闲 27979080 字节（3 块帧缓冲约 5.5 MB 常驻，关流后不释放，供下次打开复用）。
  - 联网检查改为最多试 2 次：这一版第一次上板时，3 次开机里有 1 次第一次关联就报“找不到接入点”（原因 201），后 2 次正常；加一次重试后 3/3 第一次就成功，重试没有被用到。
  - 没做的：没有人工看画面内容、颜色和方向（只用字节统计确认不是空帧），没有 H.264 编码、长时间取流和帧率测试；按键只核对了空闲状态，没有实际按下测试。
- 网络引擎（2026-12-17，第六版固件）：
  - 历史样例由 `core/desk` 订阅网络事件并输出日志。
  - 存储：新配置项 `import_space` 让引擎只读另一套固件的凭据命名空间，从不写、擦或提交它；引擎自己写的只进 `space`（这里是 `xiaotai_net`）。不带配网，所以配网页、串口配网和协处理器升级命令都关了；升级命令改成编译选项，因为它要用端口的 HTTP 客户端，ESP-IDF 端口还没有。
  - 固件：0 告警，1114336 字节，SHA-256 `c588240f758e36aca7e8a0169ee6dec5ea1217643b4bd8126638af5c4d9f5ce6`，0 个 TiRTC 符号。
  - 改 `nvs` 之前，先把整个 `nvs` 分区（0x9000，16 KB，按板上分区表核实）只读备份，两次读出一致，可原样写回。
  - 复位 3 次，3/3 正常启动；每次都是：能力核对 `met, missing 0x0`；屏、音频、摄像头（3/3 帧）、按键检查都是 0 失败；引擎找到 2.x 的网络（只读），第 1 次尝试就成功，框架启动后约 4.2 s 拿到 DHCP 地址；控制台打出“网络已连上”；协处理器身份与上一版相同；请求断开后 48 ms 进入“保持断开”，控制台打出“网络已断开”；`self-test: 10/10`；0 条错误日志，异常 0 次，仍只有那 1 条 ESP-Hosted 警告。
  - `nvs` 逐条对比（只比哈希，不读出内容）：开机前 21 条记录在 3 次开机后全部一字不差，包括 2.x 的 `wifi_cfg` 凭据和历史；只多了 1 条 `xiaotai_net` 的连上过的网络。之后再开机，`nvs` 不再变化。
  - 内存（断网后）：内部 RAM 空闲 333399 字节、最低 148868 字节（比上一版少约 11 KB，是引擎的工作任务和队列）；PSRAM 空闲 27974924 字节。
  - 没做的：没有测断线重连、长时间在线和配网；协处理器升级不可用。
- HTTP、身份与日志脱敏（2026-12-17，第七版固件）：
  - 结构：端口层有了 ESP-IDF 的 HTTP（`port/esp-idf/http.c`，基于 `esp_http_client`，阻塞读写、按剩余时限设超时，HTTPS 用证书包），协处理器升级命令重新打开、编译链接通过。身份引擎（`core/identity`，从 2.x 迁入）作为第一个框架模块运行，只读 2.x 存的设备凭据。
  - 日志：联网成功只打印“拿到 IPv4 地址”和代次；ESP-IDF 自带的 IP 事件处理原先在信息级打印地址、掩码和网关，现在压到警告级。3 次开机的串口日志里 0 个 IP 地址。
  - 固件：0 告警，1475024 字节（多出的约 352 KB 是 HTTP 客户端、TLS 和证书包），SHA-256 `f70f6997f5ccec408d5074ab1c0a3a3dd8edb16552c67fe7ffdb0c70385a5ca3`，0 个 TiRTC 符号。
  - 复位 3 次，3/3 正常启动；每次都是：身份 `valid, generation 1`（不打印设备号和密钥）；屏、音频、摄像头、按键、网络检查都是 0 失败；约 4.2 s 拿到地址，请求断开后 45～54 ms 进入“保持断开”；`self-test: 10/10`；0 条错误日志，异常 0 次。
  - `nvs`：3 次开机前后整个分区的 MD5 和上一版留下的一致，身份引擎和网络引擎都没有写入。
  - 内存（断网后）：内部 RAM 空闲 328703 字节、最低 144172 字节；PSRAM 空闲 27974924 字节。
  - 没做的：没有在板上实际跑协处理器升级和任何 HTTP 请求（只验证编译链接和主机测试）；没有测断线重连的实板场景（主机测试已覆盖）。
- 实时状态屏（2026-12-17，第八版固件）：
  - 历史样例用 `app/status_panel` 显示状态条。当前界面入口见[开发](#开发)。
  - 固件：0 告警，1481968 字节，SHA-256 `8ee6986963f1183042d72d3db6d9988909bfc589aa9f63dcf41090c8c4a13bb4`，0 个 TiRTC 符号。
  - 复位 3 次，3/3 正常启动；每次都是：整屏首绘 60 ms，之后每次只重画 2～3 条、9～17 ms，0 次超过 200 ms，0 次送屏错误；联网和断网各让 Wi-Fi 行重画 1 次；按键约 470 次轮询、触摸约 156 次轮询，0 错误；注入的按键和触摸都上了屏；屏驱动 25～26 次传输 0 超时。
  - 其余：自测 10/10；身份 `valid`；屏、音频、摄像头、按键、网络、状态屏检查都是 0 失败；串口 0 个 IP 地址；0 条错误日志、异常 0 次；`nvs` MD5 不变。
  - 内存（断网后）：内部 RAM 空闲 285211 字节、最低 143292 字节（比上一版少约 43 KB：38 KB 是 40 行送屏条带，其余是面板任务栈）；PSRAM 空闲 27974924 字节。
  - 没做的：没有人实际按键和触屏（按键与触摸的轮询链路 0 错误，计数上屏用注入事件验证）；没有人工看面板画面。
- 真实 HTTP、服务发现与省内存（2026-12-17，第九版固件）：
  - 结构：服务发现迁入 3.0 的 `net/discovery`（L3，纯 C）；固件联网后经它和端口 HTTP 客户端对官方发现地址发一次只读 GET；状态屏送屏条带从 40 行降到 24 行。
  - 固件：0 告警，1490384 字节，SHA-256 `440f2ada3c72dd94228c8c747a533e30cf6eaaae9edb77c1db213667492281bf`，0 个 TiRTC 符号。
  - HTTP：复位 3 次，3/3 都是状态码 200、391 字节、85～93 ms，读到 8 个服务（必需的 device、mqtt 都在，0 个被拒）；串口 0 个 IP 地址。
  - 其余：自测 10/10；身份 `valid`；屏、音频、摄像头、按键、网络、状态屏检查都是 0 失败；状态屏首绘最慢 69 ms，0 次超过 200 ms；断开 49～53 ms；0 条错误日志、异常 0 次；`nvs` MD5 不变。
  - 内存：断网后内部 RAM 空闲 300451 字节，比上一版多 15240 字节；最大空闲块 147456 字节，多 16 KB。最低水位仍是 143292 字节：新加的分阶段打印表明，hal 初始化后最低已到 161104，音频检查打开 I2S 时降到 145004，联网再降到 143292，都在状态屏分配之前，所以条带变小不影响最低水位。
  - 没做的：没有走 HTTPS；没有改音频驱动的 DMA 缓冲来抬最低水位。
- 清单驱动构建（2026-12-17，第十版固件）：
  - 结构：组件列表、板包目录和产品需求位都由 `tools/generate_3_0_config.py` 从 `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json` 和 `products/companion/product.json` 生成，工程不再手写；生成的组件列表与上一版手写的完全相同，需求位同为 0x0000033D。
  - 固件：0 告警，1490512 字节（多出的 128 字节是开机打印的清单行），SHA-256 `1fe0cbc69fb8480dd292996c60748222c68188038c2d015552be5cb04f1c4351`。
  - 复位 3 次，3/3 打印同一条清单行，需求位核对 `met, missing 0x0`；自测 10/10；屏、音频、摄像头、按键、网络、状态屏检查都是 0 失败；HTTP 3/3 状态码 200、391 字节、89～261 ms（客户端计时）；串口 0 个 IP 地址；0 条错误日志、异常 0 次；`nvs` MD5 不变。内存与上一版相同：内部 RAM 空闲 300451 字节、最低 143292 字节。
- 内部 RAM 低点量清与清单收口（2026-12-17，第十一版固件）：
  - 量法：每个检查阶段用 ESP-IDF 的局部最低监测单独记本阶段最低。前几版报的“最低 143292”是 ESP-IDF 的“开机以来最低”：PSRAM 支持在开机后留出的 192 KB 内部池被它一直算作 0（开机时两者正好差 195667 字节，等于这个池的空闲），并不是内存真到过的低点。
  - 改前（第十版加阶段监测）：最低出在 HTTP 请求阶段，293283 字节；开机进 `app_main` 时 357503，hal 初始化后最低 356755，屏检查 315755，音频检查 338727（I2S 每个方向 6×240 帧 = 5760 字节 DMA，只在检查时打开），框架启动 330787，状态屏启动 300151，联网 298223。
  - 改动：协处理器 SDIO 收发队列从各 20 降到各 10，每个排队的包占一块 1536 字节的内部 DMA 缓冲，最坏情况从约 60 KB 压到约 30 KB。
  - 改后：复位 3 次结果相同，最低仍在 HTTP 阶段，294771 字节（+1488）；断网后空闲 301915（+1488）；最大空闲块 147456。这次只发一个小请求，队列远没排满，所以实测只多了 1.5 KB，省下的主要是大流量时的上限。
  - 清单收口：开机标题和屏上板名取生成的 `XIAOTAI_BOARD_TITLE`（`Waveshare P4`），哪几项零件检查要跑按生成的需求位决定。
  - 固件：0 告警，1491488 字节，SHA-256 `e7656a443997517997c2a70a4ebf60cbacd981c3342fb8e57c249cd32ff1bf51`，0 个 TiRTC 符号。
  - 其余：复位 3/3；自测 10/10；屏、音频、摄像头、按键、网络、状态屏检查都是 0 失败；音频采集 0 溢出、放音 0 欠载；C6 协处理器信息正常；HTTP 3/3 状态码 200、391 字节、84～183 ms，8 个服务；状态屏最慢 67 ms；串口 0 个 IP 地址；0 条错误日志、异常 0 次；`nvs` MD5 不变。
  - 没做的：没有压大流量验证 10 个队列下的吞吐；没有动 I2S 的 DMA 大小（它不在低点阶段）。
- RTC 后端契约、MQTT 端口与信令在线底座（2026-12-17，第十二版固件）：
  - 结构：端口的标准 esp-mqtt 后端（`port/esp-idf/mqtt.c`，`espressif/mqtt` 1.1.0，哈希与 2.x 锁定一致）、`net/signaling`（信令信封分类器和设备在线）、`net/rtc` 的后端契约与会话核心都编进固件；开机在网络检查后加一项信令检查，不连代理、不呼叫。
  - 固件：0 告警，1518688 字节（多 27200 字节，主要是 esp-mqtt 客户端），SHA-256 `4e466bfe73678ebb8f25574c9adf7d452180ba9686075b7b5dc1474c77862bbe`，0 个 TiRTC 符号。
  - 信令检查：复位 3 次，3/3 都是信封分类 3/3；在线客户端创建 0x0、未启动时心跳 0x103（按约定拒绝）、销毁 0x0；回环呼叫通话中状态正确、结束回到空闲，就绪、接通、回送帧、结束、停止各 1 次，0 次错配回调；信令检查 0 失败。
  - 其余：自测 10/10；屏、音频、摄像头、按键、网络、状态屏检查都是 0 失败；HTTP 3/3 状态码 200、391 字节、95～105 ms，8 个服务；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 内存：最低仍在 HTTP 阶段，294179 字节（比上一版少 592）；信令检查阶段最低 297659，不是新低点；断网后空闲 301323；最大空闲块 147456。
  - 没做的：没有连任何 MQTT 代理（断线重连、心跳和信令只在主机测试里用进程内代理验证）；没有接 TiRTC 后端。
- 会话独占仲裁与手机式来电（2026-12-17，第十三版固件）：
  - 结构：`core/call` 作为框架模块接管桌面样例的来电，走 `net/rtc` 的回环后端；音频租约是框架活动 `call`；框架开了终态保留槽。开机自测从 10 步变成 12 步。
  - 固件：0 告警，1524128 字节（多 5440 字节），SHA-256 `60b4375af744017f2f7f51fb209ebb6b00c7f5b7010d4583a6089f27deafd72e`，0 个 TiRTC 符号。
  - 复位 3 次，3/3 都是：自测 12/12；`call check` 0 失败：来电 3 路（2 路在 AI 对话中转为提醒，一路拒接、一路接听），第二路来电回忙音 1 次，接通 1 次，结束 3 次，最后一路未接超时，发件箱 0 丢失；状态屏最后一行随通话状态各重画 1 条。
  - 其余：屏、音频、摄像头、按键、网络、信令、状态屏检查都是 0 失败；HTTP 3/3 状态码 200、391 字节、86～96 ms，8 个服务；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 内存：最低仍在 HTTP 阶段，292555 字节（比上一版少 1624，主要是框架和通话模块的状态）；断网后空闲 299699。
  - 没做的：没有接真实 RTC 包，通话只走回环；没有人按键接听。
- TiRTC 后端、ESP-IDF 6.1 实链与 HTTP 连发基准（2026-12-17，第十四版固件）：
  - 默认构建（不含 TiRTC）：0 告警，1524640 字节（多 512 字节，是基准代码），SHA-256 `3453a95f5920ec644e4c459e872f56200c55af7d70d3aa3cc0905038839b7240`，0 个 TiRTC 符号。
  - HTTP 连发基准（SDIO 收发队列各 10）：网络就绪后对官方发现地址连发 5 次只读 GET，间隔 100 ms。复位 3 次，每次都是 5/5 状态码 200、391 字节，耗时（最小/中位/最大）69/83/96、68/79/95、71/75/93 ms；链路没掉，0 失败；HTTP 阶段内部 RAM 最低 292539 字节，和单次 GET 时（292555）基本一样，10 个队列在这种连发下没有压出新低点。
  - 可选的 TiRTC 构建：官方组件仓固定提交的 ESP-IDF 6.1 库（2.6.3，SHA-256 与官方契约一致），配置阶段逐个核对文件哈希、芯片、ESP-IDF 版本、1000 Hz 节拍和 newlib，编译期核对 FreeRTOS 结构尺寸。基础版原来用 picolibc、100 Hz，`StaticTask_t` 是 100 字节，官方库按 newlib 的 340 字节编，第一次编译就被尺寸核对拦下；TiRTC 构建因此叠加 `sdkconfig.tirtc` 换成 newlib 和 1000 Hz。
  - 当时的构建结果为 0 告警，1906688 字节（多 382048），SHA-256 `a3f4bc3e80d2eb41606604f5e6979afcdfe81058c8662d588f92ffff5edba716`，DIRAM 静态占用多 8832 字节（主要是回调环）。
  - TiRTC 构建上板一次：复位 3/3，自测 12/12，`tirtc check` 都是版本 v2.6.3、初始化 0、JitterBuffer 显示包里没有，只初始化再释放，不启动、不连服务器、不呼叫；其余检查 0 失败；HTTP 基准 3 次都是 5/5；0 条错误日志、异常 0 次；内部 RAM 最低 277951（比默认构建少 14588），最大空闲块 139264；`nvs` MD5 不变。随后烧回默认构建。
  - 没做的：官方 2.6.3 没有 `TiRtcEnableAudioJitterBuffer`，后端按弱引用调用，链接后为空，JitterBuffer 实际没开；没有启动 TiRTC、没有登录、没有呼叫，PCMA 收发只在主机假包上验证。
- 通话媒体 PCMA 8k 与真麦克风回环（2026-12-17，第十五版固件）：
  - 结构：`core/media`（G.711 A 律、2 倍降/升采样，从 2.x 迁入）接进 `core/call`：接通开桥、结束关桥，麦克风帧编成 PCMA 8 kHz 经会话发出，收到的解码升回 16 kHz 交给产品；RTC 后端契约加可选 `poll`。开机自测从 12 步变成 14 步（通话中 25 帧合成音回环、挂断后媒体不通）；新增媒体检查 `main/media_check.c`。
  - 固件：0 告警，1531184 字节（多 6544），SHA-256 `cb683e4f177723865b846f8a01c80ab8a211bf536a13a4044f67a61a1b4afbcd`，0 个 TiRTC 符号；依赖锁不变。
  - 复位 3 次，3/3 都是：自测 14/14；媒体检查 0 失败：ES8311 麦克风 16 kHz 第 0 声道 1 s 共 50 帧，编成 PCMA 8k 发出 50、收回 50、解码后 16000 点，拒收 0、丢帧 0、读错 0、溢出 0；输入/解码 RMS 102/104、236/236、137/138（环境声，不外放）；挂断后通话空闲，桥开 2 关 2（自测 1 次 + 媒体检查 1 次），内部 RAM 差 +0 字节。
  - 其余：屏、音频（采集溢出 0、静音写欠载 0）、摄像头、按键、网络、信令、状态屏检查都是 0 失败；HTTP 基准 3 次都是 5/5 状态码 200；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 修正：媒体检查第二次打开音频组时，ES8311 驱动重新配置功放脚，ESP-IDF 6.1 报一次 `gpio: conflict found for GPIO[53]` 警告；改成功放脚只配置一次后警告消失（功放全程关闭）。
  - 内存：最低点移到媒体检查阶段，279595 字节（比上一版的 HTTP 阶段 292539 少 12944）：这一段麦克风 DMA 缓冲和网络引擎上电重叠；阶段结束回到 295899，与通话检查后相同。
  - 没做的：没有外放（只统计解码后的 RMS）；没有接真实 RTC，PCMA 只走板上回环。
- AI 对话状态、字幕上屏与交互回退（2026-12-17，第十六版固件）：
  - 结构：桌面样例的 AI 改由 `core/ai_chat` 管（空闲、在听、思考、播报、暂停，音频租约是活动 `ai`）；字幕、情绪、状态走事件总线，状态屏多两行：AI 状态（含情绪、被来电暂停）和最新一句字幕。开机自测从 14 步变成 15 步（多一步 `speak`：AI 带情绪说两句，接着来电在播报中转为提醒）；开机按需求位 0x0000033D 选出 AI 交互方式“屏+触摸”（`touch-full`，与产品清单一致）。
  - 固件：0 告警，1535056 字节（多 3872），SHA-256 `21d3a4f8cd54b1a1c7e820f546a597cc1360c97773a6cb3cb0262692a8f77869`，0 个 TiRTC 符号；依赖锁不变。
  - 复位 3 次，3/3 都是：自测 15/15；`ai chat check` 0 失败：最后在听且握着音频，对话 1 次、轮次 1、字幕 2 句、情绪 1 次（happy），播报中来电拒接后照常、接听时被抢占 1 次、通话中想恢复被拒 1 次，事件 0 丢失；状态屏最后两行是 `AI LISTENING  HAPPY` / `SAYS HOW CAN I HELP?`；`call check`、媒体检查（50/50 帧，0 丢、0 溢出）都是 0 失败。
  - 其余：屏、音频、摄像头、按键、网络、信令、状态屏检查都是 0 失败；HTTP 基准 3 次都是 5/5 状态码 200；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 内存：最低点仍在媒体检查阶段，278827 字节（比上一版少 768，是 AI 对话模块的状态）。
  - 没做的：AI 说的话由桌面样例代替 AI 服务给出，没有连真实 AI 服务；字幕不外放语音。
- JSON 协议帧驱动 AI 字幕与来电仲裁、指纹跨擦除稳定（2026-12-17，第十七版固件）：
  - 结构：新增 `core/protocol`（通话信令、AI 分句字幕带平台十个情绪词与整句标记、设备档案的 JSON 解析与生成）；桌面样例改由真实 JSON 帧驱动 `core/ai_chat` 和 `core/call`，本机接听、拒接、挂断后写出回执帧。开机自测从 15 步变成 20 步（字幕帧 3 步含一条句中帧；来电、拒接、接听、挂断都改发信令帧；多畸形帧、未知情绪词、设备档案帧 3 步）。新增 `protocol check`：用本板的芯片、板卡 ID、硬件版本写一条设备档案帧再解析回来比较，再确认未知情绪词的字幕帧被拒；联网后多一行 `fingerprint:`，只报指纹是哪种形式，不打印指纹。
  - 固件：0 告警，1545264 字节（多 10208），SHA-256 `de63aeef19b2a8773bb9bd7d0af10b5e67aa382bd9fb333636e761705f7678b6`，0 个 TiRTC 符号；依赖锁不变。
  - 复位 3 次，3/3 都是：自测 20/20；`call check`（来电 3、转提醒 2、回忙音 1、接通 1、结束 3）、`ai chat check`（对话 1、轮次 1、字幕 2 句、情绪 1 次 happy、被抢占 1、通话中被拒 1、状态屏 `AI LISTENING  HAPPY` / `SAYS HOW CAN I HELP?`）均通过。
  - `protocol check`（186 字节的设备档案帧写出、解析回来一致）、媒体检查（50/50 帧，0 丢、0 溢出）都是 0 失败；`fingerprint: 3.0 form from the station MAC alone, 17 characters, stable across a full erase`。
  - 其余：屏、音频、摄像头、按键、网络、信令、状态屏检查都是 0 失败；HTTP 基准 3 次都是 5/5 状态码 200；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 内存：最低点仍在媒体检查阶段，278779 字节（与上一版差 48）。
  - 没做的：帧由自测脚本给出，没有连真实信令服务和 AI 服务；固件版本文本不是 x.y.z，设备档案按开发版（0.0.0、构建号 0）发；没有做整片擦除来实测指纹（这块板只做开发烧录），擦除前后不变由主机测试 `identity_fingerprint_stable` 锁定。
- 真实版本号、信令桥双向串联与联系人（2026-12-17，第十八版固件）：
  - 结构：固件版本只有一个来源，仓库根的 `VERSION`（当时为 `3.0.0-dev`），生成器把它写进生成的头和 CMake 片段，工程设成 `PROJECT_VER`；设备档案由 `xiaotai_protocol_profile_fill()` 按真实版本发（`3.0.0`、构建号 0，`-rc.N` 发 N、正式版 1000），不再有 0.0.0 占位。
  - 当时新增 `core/contacts`（设备与微信联系人簿，从 2.x 联系人模块迁入列表解析和名字匹配，加拨号号码）和 `core/bridge`（信令桥：在线连接的帧交给桌面样例，回执帧和每次上线的设备档案交回发送函数）；`net/signaling` 的 presence 多一个帧主题（整条收齐交给 L2）和回执主题发布。板上的发送函数是控制台打印，不连真实信令服务。
  - 新增 `bridge configure`（固件版本与生成的版本一致）和 `bridge check`：在 20 步自测之后再跑 11 步信令自测（联系人、上线发档案、设备联系人按号码来电被认出并由服务端接听、挂断，微信联系人来电被拒，AI 整句带情绪，被拒帧只计数），并核对状态屏跟着重画到最新快照、最后一行是这句字幕；`protocol check` 改为核对 `PROJECT_VER` 与生成版本一致、档案与信令桥发出的完全相同。
  - 固件：0 告警，1553312 字节（多 8048），SHA-256 `99a77cc48696caa7668845ab46d4883a680ee7dadac931cc8f2c52a93f1743e4`，应用描述里的版本是 `3.0.0-dev`，0 个 TiRTC 符号；依赖锁不变。
  - 复位 3 次，3/3 都是：自测 20/20；信令自测 11/11，`bridge check` 0 失败（状态快照修订 26 → 37，屏重画 9 次到最新，屏上 `CALL IDLE  ENDED 6` / `SAYS NICE TO MEET YOU.`；信令桥收 6、拒 1、发 9（其中档案 1、回执 8），发送失败 0）。
  - `protocol check`（`firmware 3.0.0-dev (expected 3.0.0-dev)`，186 字节设备档案 `"firmware_version":"3.0.0","build_number":0`，`hw_rev` 为 `rev3`，与信令桥发出的相同）、`call check`、`ai chat check`、媒体检查都是 0 失败。
  - 其余：屏、音频、摄像头、按键、网络、信令、状态屏检查都是 0 失败；HTTP 基准 3 次都是 5/5 状态码 200；0 条错误日志（3 条警告都是协处理器复位提示）、异常 0 次；串口 0 个 IP 地址；`nvs` MD5 不变。
  - 内存：最低点仍在媒体检查阶段，275499 字节（比上一版少 3280：信令桥的档案缓冲、控制台的输出缓冲和 4 个样例联系人都是静态内存）。
  - 没做的：信令帧由自测脚本按在线连接的事件交给信令桥，没有连真实 MQTT 代理和信令服务（真代理上的双向收发由主机测试 `core_bridge` 用进程内代理验证）；联系人是 4 个编造的样例，没有拉取真实联系人列表，也没有碰任何微信账号。
