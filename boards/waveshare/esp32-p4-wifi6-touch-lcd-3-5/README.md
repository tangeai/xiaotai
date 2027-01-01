# 微雪 ESP32-P4-WIFI6-Touch-LCD-3.5（芯片 rev3）· 3.0 板卡清单

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md)。按 `waveshare-esp32-p4-wifi6-touch-lcd-3-5` 选包，重启后核对 `3.0.0`（build 1000）。

[中文详页](../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) · [English guide](../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.en.md) · 固件版本与验证范围以详页为准。

3.0 的 schema 2 板卡清单：只写硬件事实。共享产品清单（应用、交互偏好、可选功能）在 [`products/companion`](../../../products/companion/product.json)。

工程是各板共用的 [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt)，P4 的依赖、分区和 `sdkconfig` 默认值在 [`firmware/esp-idf/common/chips/esp32p4`](../../../firmware/esp-idf/common/chips/README.md)。编译、烧录和实板记录见[板卡使用说明](../../../docs/boards/waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md)。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-P4，芯片版本 3.x（rev3.2 实测），16 MB flash，32 MB 十六线 PSRAM；ESP-IDF 6.1 |
| 屏 | 480×320 彩色 LCD，ST7796，SPI |
| 触摸 | FT5x06，I2C |
| 音频 | ES8311，16 kHz；采集双声道：麦克风 + 回采（回声消除用） |
| 摄像头 | OV5647，MIPI CSI，1280×960；P4 硬件 H.264 编码 |
| 按键 | 一个主按键 |
| 网络 | Wi-Fi 由板上 ESP32-C6 协处理器经 SDIO 提供（`wifi-hosted`） |
| 串口 | UART0 经板上 USB 转串口芯片（CH343）引出，115200 |
| 级别 | T3：彩屏 + 音频 + H.264 摄像头 |

详页所列的整片包从 `0x0` 写入，会覆盖 NVS（非易失存储）。先备份，写完重新配网和绑定。开发时若需保留配置，先读回分区表，确认 `nvs` 在 `0x9000`、`phy_init` 在 `0xf000`、唯一的 `factory` 在 `0x10000`，再按板卡指南仅写应用。

通用入口（激活 ESP-IDF 6.1 环境后在仓库根目录执行；可用 `--tirtc-dir` 指定本地 SDK，优先于环境变量 `XIAOTAI_TIRTC_DIR`）：

```sh
python tools/build_3_0.py --board boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/board.json --product products/companion/product.json --out build/p4
```

输出目录须为空，这样旧的 sdkconfig 不会盖住新引脚。改接线只改 `board.json`，板表和引脚在每次构建时重新生成，不入库。

板表：`board.json` 的 `wiring` 生成 `xiaotai_board_gen.c`（纯 C，`xiaotai/board_ops.h`），驱动在 `hal/drivers`。已接入：

- 共享 I2C 总线：1 号口，SDA 7、SCL 8，400 kHz。
- 屏：ST7796，SPI2，SCLK 21、MOSI 20、CS 23、DC 26、复位 27；背光 PWM 28；FT5x06 触摸在 I2C 上，复位 29。
- 音频：ES8311，I2C 地址 0x18、100 kHz；I2S1，MCLK 13、BCLK 12、WS 10、DIN 11、DOUT 9，16 kHz，MCLK 256 倍；DMA 6 块 × 240 帧；功放 GPIO53 高电平开、等 120 ms；麦克风增益 30 dB。
- 网络：ESP32-C6 协处理器的 Wi-Fi，ESP-Hosted 经 SDIO（4 线，40 MHz；CLK 18、CMD 19、D0～D3 14～17；协处理器复位 GPIO54 低有效）。C6 的型号、协议版本和总线策略写在 `board.json` 的 `coprocessors.c6`，连同引脚生成到 `xiaotai_hosted.defaults`，零件在 `hal/drivers/hosted`。C6 上要先有 ESP-Hosted 3.0.7 的 `eh_cp_wifi_sta` 固件；这版固件只读它的版本，不升级它（`provisioning` 为 `manual`）。
- 摄像头：OV5647，MIPI CSI，配置走共享 I2C 总线（地址 0x36，100 kHz，ID 0x5647）；输出 1280×960 YUV420，安装方向顺时针转 270°（`rotation` 3），3 块帧缓冲；开流写 3 个防闪烁寄存器。传感器型号和格式在 `firmware/esp-idf/common/chips/esp32p4/sdkconfig.defaults`，零件在 `hal/drivers/camera`。
- 按键：主按键 GPIO35，低电平按下，内部上拉，去抖 50 ms。
