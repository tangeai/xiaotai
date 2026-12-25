# 立创·实战派 ESP32-S3 · 3.0 基础版

[返回开发板目录](../README.md)

板卡 ID：`lckfb-szpi-esp32s3-v3`。这是同一块实战派 ESP32-S3（PCB V1.0.1）的 3.0 基础版清单，**还没有发布固件，也还没有上板**。已发布、已实板验证的 2.x 固件见 [`lckfb-esp32s3`](../lckfb-esp32s3/README.md)，两者各编各的。

## 烧录

板上的 USB 口接芯片的 USB Serial/JTAG，下载和控制台走同一个口。开发烧录只写应用槽 `factory`（0x10000），前提是板上已经是本工程的分区表，此时 `nvs` 里的设置、配网和绑定保留。先读回板上的分区表，再由工具核对：

```sh
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32s3/szpi-s3-xiaotai --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# 打印：python -m esptool --chip esp32s3 -p <串口> ... write-flash 0x10000 <构建目录>/szpi_s3_xiaotai.bin
```

**板上装着 2.x 时不能这样烧。** 2.0.0 起的 [2.x 固件](../lckfb-esp32s3/README.md)是双 OTA 布局：0x10000 是 `otadata`，`ota_0` 从 0x20000 开始。把 3.0 应用写到 0x10000 会同时覆盖这两处，2.x 无法再启动，板上的旧分区表也不认识 `factory`。工具会报 `board has no app slot factory` 并拒绝，不要去掉 `--board-partition-table` 硬写。从 2.x 换到本版要连引导程序和分区表一起换，步骤还没有验证。

不要用 `idf.py flash` 或 `write-flash @flash_args`：它们会改写引导程序和分区表。板子跑飞时按住 BOOT 再按 RST 进下载模式。

## 首次使用

开机后屏幕亮起，显示 3.0 实时状态；按 BOOT 键或点屏幕。基础版不带配网，网络取设备里已存的。开机时只初始化屏、背光和按键（开机瞬间不要按住 BOOT，否则启动会停在 `hal live prepare failed`），音频和摄像头到用时才打开，没有开机自检。步骤随第一次实板验证补全。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S3（ESP32-S3-WROOM-1-N16R8），16 MB Flash，8 MB 八线 PSRAM |
| 屏幕 | 320×240 LCD（ST7789，SPI） |
| 触摸 | FT5x06（I2C） |
| 按键 | BOOT（主按键） |
| 麦克风 | ES7210（I2C 0x41），TDM 4 槽，两路麦克风 + 一路回采参考 |
| 喇叭 | ES8311 + 功放（功放使能在 PCA9557 IO1 上） |
| 摄像头 | DVP，GC2145 或 GC0308 |
| 网络 | Wi-Fi |
| 级别 | T2 |

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES7210，16 kHz 16 位，I2S0 TDM 4 槽（MIC1、参考、MIC2、空），MIC1/MIC2 增益 24 dB |
| 放音 | ES8311，16 kHz 16 位双声道，I2S0 标准模式（槽宽 32 位，与采集共用 BCLK）；音量 1–100 映射到 −49.5–0 dB，0 为静音 |
| 摄像头 | 320×240 YUV422，XCLK 20 MHz，帧缓冲 2 个在 PSRAM，DMA 单块上限 8 KB |
| 视频编码 | 软件 JPEG（esp_new_jpeg，4:2:0，质量 60），每帧单独成 MJPEG 关键帧；发出前过核心层 MJPEG 帧检查 |

## 环境与依赖

ESP-IDF 6.1（Xtensa 工具链 esp-15.2.0_20251204）。依赖组件由 `main/idf_component.yml` 钉版本（`esp_codec_dev` 1.6.2、`esp32-camera` 2.1.7、`esp_new_jpeg` 1.0.2、`mqtt` 1.1.0）。TiRTC SDK 只从官方组件仓取包并核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/lckfb/szpi-esp32s3-v3/board.json`](../../../boards/lckfb/szpi-esp32s3-v3/board.json) 与[板级说明](../../../boards/lckfb/szpi-esp32s3-v3/README.md)；原理图以立创开发板官方资料为准。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)；工程在 [`firmware/esp-idf/esp32s3/szpi-s3-xiaotai/`](../../../firmware/esp-idf/esp32s3/szpi-s3-xiaotai/README.md)，`main/` 只调用 ESP-IDF 各板共用的 L6 应用。

## 编译

```sh
idf.py -C firmware/esp-idf/esp32s3/szpi-s3-xiaotai -B <构建目录> set-target esp32s3
idf.py -C firmware/esp-idf/esp32s3/szpi-s3-xiaotai -B <构建目录> build
```

可选 TiRTC 构建见工程说明。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

## 排查

- 烧完看不到开机日志：控制台在 USB Serial/JTAG 口上，换口或重新插拔后再开串口。
- 屏不亮：先看开机日志有没有 `hal live prepare failed`。屏的片选在 IO 扩展器（0x19）上，扩展器不应答时板表初始化就会失败。
- 触摸方向反了：板表里的 `touch_mirror_x` / `touch_swap_xy` 按实板再定。
- 没有声音：放音走 ES8311（0x18），采集走 ES7210（0x41），功放由扩展器（0x19）IO1 控制。当前固件不打印 I2C 应答地址，要用逻辑分析仪或另写的探测固件确认。
- 摄像头不出帧：摄像头到用时才打开，开机日志里没有它，要看打开摄像头那一刻的日志里的传感器 PID（GC2145 为 0x2145，GC0308 为 0x9b）；PID 不对多半是供电（扩展器 IO2）没打开或 XCLK 没起来。

## 验证状态与已知限制

- 板卡清单 `status` 为 `bring-up`：不进下载页和发布资产。
- 只编译、未上板（2026-12-18）：
  - 默认构建：ESP-IDF 6.1.0 干净树，0 编译告警，应用 1390944 字节（0x153960），0 个 TiRTC 符号；ES7210、ES8311、I2S TDM、`esp_camera_init`、`jpeg_enc_process`、MJPEG 帧检查和通话视频发送都链接进来，传感器驱动只编入 GC2145 与 GC0308。
  - TiRTC 构建（2.6.3，3 个官方文件哈希核对通过）：0 编译告警，应用 1693152 字节（0x19d5e0），`TiRtcInit` 链接进来，`tirtc_abi.c` 的结构尺寸断言编过。
  - ESP-IDF 配置阶段另有 5 条它自己的组件校验提示（`esp_wifi` 与 `wpa_supplicant` 互用私有头文件），用芯片自带 Wi-Fi 的工程都有，不是编译告警。
  - 没有烧到板上，屏、触摸、按键、Wi-Fi、音频、摄像头都还没有实板证据。
- TODO：首次上板后补串口日志摘要、固件 SHA-256 和功能矩阵。
