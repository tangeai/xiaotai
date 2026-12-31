# 微雪 ESP32-C6-Touch-AMOLED-1.8 V2 · 3.0 基础版（T1）

[返回开发板目录](../README.md)

`waveshare-esp32-c6-touch-amoled-1-8-v2` 使用独立的 ESP32-C6 主控。请勿选用 P4 板载 C6 的协处理器固件。

先核对硬件版本。本页只适用**硬件 V2**（CO5300 屏、CST820 触摸）。V1 的屏和触摸控制器不同，V3（PCB 丝印 V1.2）改过部分引脚，都不能用这份固件。各版本的区别见[厂商的硬件版本说明](https://docs.waveshare.net/ESP32-C6-Touch-AMOLED-1.8/)。

## 烧录

### 候选版整片安装

从 [rc.4 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 下载 `v3.0.0-rc.4_waveshare-esp32-c6-touch-amoled-1-8-v2_merged.bin`，对照同页 `v3.0.0-rc.4_SHA256SUMS.txt` 核验 SHA-256。板型或校验值不符就停止。

**整片包会覆盖 NVS（非易失存储）中的 Wi-Fi 和绑定。** 先备份，确认可重新配网、绑定后，用 USB 数据线接板上 USB Serial/JTAG 口，关闭串口监视器。用 esptool 将整片包从 `0x0` 写入，不能用应用槽地址。写入校验成功后重启，核对版本 `3.0.0-rc.4`（build 4）。

本板 rc.4 **跳过语音测试**。首次使用先检查显示、配网和绑定。

### 源码分文件烧录

按[编译](#编译)生成工程。先备份并核对 `flasher_args.json` 的地址与板上布局，确认没有覆盖 `nvs` 后执行下列命令。

```sh
idf.py -C <输出目录>/project -B <输出目录>/build -p <串口> flash monitor
```

这条命令会写引导程序、分区表和应用，不擦除 `nvs`。[分区表](../../../firmware/esp-idf/common/chips/esp32c6/partitions.csv)只有一个应用槽 `factory`（`0x10000`），没有 OTA 备用槽。分区位置与 2.x 固件相同，但旧配置能否直接沿用还没验证。连不上时，按住 BOOT 再插 USB，进入下载模式。

## 首次使用

开机后屏幕显示竖屏触摸界面。没有存过 Wi-Fi 时，用手机连设备热点打开配网页，或走串口配网。BOOT 键兼任主键。开机时不要按住 BOOT，否则会进下载模式。

手机连接屏幕所示热点，选择 2.4 GHz 网络并提交。联网后按屏幕提示绑定。若无热点，先松开 BOOT 重启，再查[网络状态](../../development/SERIAL_COMMANDS.md)。上述步骤待实板验证。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-C6，16 MB Flash，内部内存 512 KB，没有 PSRAM |
| 屏幕 | 1.8 寸 AMOLED，CO5300（QSPI），竖屏 368×448，LVGL 伴侣界面 |
| 触摸 | CST820（I2C `0x15`），轮询 |
| 音频 | ES8311（I2C `0x18`），单麦、单扬声器，功放由扩展口控制 |
| 按键 | BOOT（兼任主键）；PWR 由电源芯片管理，软件不读 |
| 网络 | Wi-Fi，热点配网和串口配网 |
| 没有 | 摄像头、回声消除 |
| 级别 | T1 |

屏幕没有独立背光，可以开关，不能调亮度。板上的姿态传感器、实时时钟、存储卡座和电池电量读取都还没接入。

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S0 两槽，麦克风 24 dB |
| 放音 | ES8311，16 kHz 16 位两槽 |
| 视频 | 无 |

两槽是总线格式，板上只有一个麦克风。

## 环境与依赖

ESP-IDF 6.1.1（RISC-V 工具链 esp-15.2.0_20251204）。组件版本钉在[芯片配置](../../../firmware/esp-idf/common/chips/esp32c6/main/idf_component.yml)：`esp_lcd_co5300` 2.2.0、`esp_codec_dev` 1.6.2、`mqtt` 1.1.0。

TiRTC 用官方组件仓的 ESP-IDF 6.1 库 2.6.3（[`net/rtc/sources.json`](../../../net/rtc/sources.json) 的 `esp32c6-idf6.1`），只取包核对哈希，不进仓库。

## 原理图与硬件资料

- [厂商原理图](https://files.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-1.8/ESP32-C6-Touch-AMOLED-1.8-Schematic.pdf)，SHA-256 `6bc07ff8bd40298e20f60a6f4f99550f5215f85457504c78bbfb16a348f6b56d`
- [Hardware IR](hardware-ir.json)：逐项写明依据是原理图、2.x 板包，还是两者一致
- [板级清单](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json)与[板级说明](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/README.md)

## 开发

硬件改动改板级清单；复位和功放时序改 `board_hooks.c`；ESP32-C6 的内存、分区和组件版本改[芯片配置](../../../firmware/esp-idf/common/chips/esp32c6/)。产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)，默认选用 [LVGL 伴侣入口](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)。本板没有 PSRAM，视频画布为可选资源，内存不足时保留基础交互。

## 编译

先激活 ESP-IDF 6.1.1，再在仓库根目录执行。输出目录须为空或不存在：

```sh
python3 tools/build.py --board waveshare-esp32-c6-touch-amoled-1-8-v2 --out <输出目录>
```

应用在 `<输出目录>/build/xiaotai_app.bin`。

AI 对话和通话要带 TiRTC。先取官方库，放在 git 忽略的 `tirtc-sdk/`，之后同一条编译命令会自动带上：

```sh
python3 tools/tirtc_sources.py fetch esp32c6-idf6.1
```

带 TiRTC 时会叠加[芯片配置](../../../firmware/esp-idf/common/chips/esp32c6/)里的 `sdkconfig.tirtc`，把 C 库换成 newlib、节拍换成 1000 Hz，与官方库一致。取过库又想编普通档，加 `--tirtc-dir=`。

## 测试

```sh
python3 tools/tests/test_generate_3_0_config.py -k waveshare_c6
python3 tools/run_3_0_host_tests.py -R "live_screen_portrait|c6_amoled|co5300"
```

### 内存与 Flash 账本

以下为 2026-12-25 的历史构建（ESP-IDF 6.1.1，按体积优化）。两列的代码版本不同，差值不能全部归因于 TiRTC，也不能用来估计 rc.4 的运行余量。

| 项 | 普通档（字节） | 带 TiRTC（字节） | 说明 |
|---|---|---|---|
| 应用镜像 `xiaotai_app.bin` | 1 929 760 | 2 303 248 | 应用分区 0xff0000，分别余 88%、86% |
| Flash 代码和只读数据 | 1 832 280 | 2 205 126 | 含中文字库约 230 KB；TiRTC 库 273 800 |
| 内部内存：`.data` + `.bss` | 15 579 + 85 056 = 100 635 | 16 219 + 111 360 = 127 579 | TiRTC 库 2 777，适配层 6 152 |
| 内部内存：放在内存里的代码 | 81 752 | 81 754 | C6 的代码和数据共用同一块内存 |
| 内部内存合计 | 182 387 / 452 112（40.3%） | 209 333 / 452 112（46.3%） | 分别剩 269 725、242 779 字节给堆、任务栈和 Wi-Fi 运行时 |

这是链接时的静态数字。开始一次对话估算至少还要 52 KB（会话任务栈 12 KB、命令缓冲 16 KB、采音放音的任务栈和缓冲 24 KB），TiRTC 自己的线程和连接另算。联网在线后的余量待实板验证。

通讯录默认留 16 个设备和 16 个微信联系人，约占 8.8 KB 静态内存。上限用构建选项 `XIAOTAI_DESK_CONTACTS_MAX` 调整（16～64，两类各算），每加 1 约多占 550 字节。

## 排查

- 黑屏：先看日志里的初始化错误。屏幕和触摸的复位都在扩展口（`0x20`）上，扩展口不应答，后面的外设都起不来。
- 画面左右偏移或边上有杂线：核对 `gap_x`，可见区从第 16 列开始。
- 触摸没反应：确认是 V2。V1 的触摸控制器型号和地址都不同。
- 没声音：先在本机采音和放音，分清是音频硬件还是网络的问题。

## 验证状态与已知限制

- rc.4 已编译，待实板验证，跳过语音测试。不能据此判断语音是否可用。
- 本地显式关闭 TiRTC 时，AI 对话和通话不能接通。无外部内存，检查运行余量时须同时记录最大连续块和内部内存最低值。
- 设备和微信联系人默认各留 16 个，按平台返回的顺序取前面的。没留下的联系人不能从这块板拨出；没留下的设备仍能打进来，来电显示它的设备号。
- 冷启动时检查 GPIO9 上 100 nF 电容对启动模式的影响。再检查屏幕四边、熄屏唤回、触摸方向、连续轮询和联网后的内存余量。
