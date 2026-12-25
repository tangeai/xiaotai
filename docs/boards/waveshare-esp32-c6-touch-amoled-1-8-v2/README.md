# 微雪 ESP32-C6-Touch-AMOLED-1.8 V2 · 3.0 基础版（T1）

[返回开发板目录](../README.md)

板卡 ID：`waveshare-esp32-c6-touch-amoled-1-8-v2`。ESP32-C6 在这块板上是主控，独立运行。**还没有发布固件，也还没有上板。**

先核对硬件版本。本页只适用**硬件 V2**（CO5300 屏、CST820 触摸）。V1 的屏和触摸控制器不同，V3（PCB 丝印 V1.2）改过部分引脚，都不能用这份固件。各版本的区别见[厂商的硬件版本说明](https://docs.waveshare.net/ESP32-C6-Touch-AMOLED-1.8/)。

## 烧录

USB 口接芯片的 USB Serial/JTAG，下载和看日志走同一个口。先按[编译](#编译)得到输出目录，再执行：

```sh
idf.py -C <输出目录>/project -B <输出目录>/build -p <串口> flash monitor
```

这条命令会写引导程序、分区表和应用，不擦除 `nvs`。分区位置与 2.x 固件相同，但旧配置能否直接沿用还没验证。连不上时，按住 BOOT 再插 USB，进入下载模式。

## 首次使用

开机后屏幕显示竖屏触摸界面。没有存过 Wi-Fi 时，用手机连设备热点打开配网页，或走串口配网。BOOT 键兼任主键。开机时不要按住 BOOT，否则会进下载模式。

以上按代码描述，步骤等首次上板后核对。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-C6，16 MB Flash，内部内存 512 KB，没有 PSRAM |
| 屏幕 | 1.8 寸 AMOLED，CO5300（QSPI），竖屏 368×448，`compact` 布局，16 像素字 |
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

暂时没有匹配 ESP-IDF 6.1 的 C6 版 TiRTC 库，所以只能编不含实时音视频的普通档，指定 TiRTC 包会报错退出。

## 原理图与硬件资料

- [厂商原理图](https://files.waveshare.com/wiki/ESP32-C6-Touch-AMOLED-1.8/ESP32-C6-Touch-AMOLED-1.8-Schematic.pdf)，SHA-256 `6bc07ff8bd40298e20f60a6f4f99550f5215f85457504c78bbfb16a348f6b56d`
- [Hardware IR](hardware-ir.json)：逐项写明依据是原理图、2.x 板包，还是两者一致
- [板级清单](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/board.json)与[板级说明](../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/README.md)

## 开发

硬件改动改板级清单；复位和功放时序改 `board_hooks.c`；ESP32-C6 的内存、分区和组件版本改[芯片配置](../../../firmware/esp-idf/common/chips/esp32c6/)。产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)，按这块板自动选触摸界面和紧凑布局。

## 编译

先激活 ESP-IDF 6.1.1，再在仓库根目录执行。输出目录须为空或不存在：

```sh
python3 tools/build.py --board waveshare-esp32-c6-touch-amoled-1-8-v2 --out <输出目录>
```

应用在 `<输出目录>/build/xiaotai_app.bin`。

## 测试

```sh
python3 tools/tests/test_generate_3_0_config.py -k waveshare_c6
python3 tools/run_3_0_host_tests.py -R "live_screen_portrait|c6_amoled|co5300"
```

## 内存与 Flash 账本

ESP-IDF 6.1.1 完整编译，普通档（不含 TiRTC），按体积优化（2026-12-25）：

| 项 | 字节 | 说明 |
|---|---|---|
| 应用镜像 `xiaotai_app.bin` | 1 908 832 | 应用分区 0xff0000，余 89% |
| Flash 代码和只读数据 | 1 811 368 | 含中文字库约 230 KB |
| 内部内存：`.data` + `.bss` | 15 571 + 102 888 = 118 459 | |
| 内部内存：放在内存里的代码 | 81 752 | C6 的代码和数据共用同一块内存 |
| 内部内存合计 | 200 211 / 452 112（44.28%） | 剩 251 901 字节给堆、任务栈和 Wi-Fi 运行时 |

这是链接时的静态数字。联网加界面同时运行时的最低余量要上板测。

## 排查

- 黑屏：先看日志里的初始化错误。屏幕和触摸的复位都在扩展口（`0x20`）上，扩展口不应答，后面的外设都起不来。
- 画面左右偏移或边上有杂线：核对 `gap_x`，可见区从第 16 列开始。
- 触摸没反应：确认是 V2。V1 的触摸控制器型号和地址都不同。
- 没声音：先在本机采音和放音，分清是音频硬件还是网络的问题。

## 验证状态与已知限制

- 状态：主机检查已通过，已编译，**待实板验证**。
- 普通档不含实时音视频，AI 对话和通话不能接通。
- TODO（首次上板）：反复冷启动（GPIO9 上有 100 nF 电容，可能影响启动模式），屏幕四边对齐、熄屏唤回，触摸方向和连续轮询，配网，收音放音和功放爆音，联网加界面同时运行时的内部内存最低余量。
