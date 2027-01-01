# 立创·实战派 ESP32-S3（320×240 彩屏）· 3.0 板卡清单

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/lckfb-szpi-esp32s3/README.md)。按 `lckfb-szpi-esp32s3` 选包，重启后核对 `3.0.0`（build 1000）。

[中文详页](../../../docs/boards/lckfb-szpi-esp32s3/README.md) · [English guide](../../../docs/boards/lckfb-szpi-esp32s3/README.en.md) · 固件版本与验证范围以详页为准。

3.0 的 schema 2 板卡清单：只写硬件事实。共享产品清单（应用、交互偏好、可选功能）在 [`products/companion`](../../../products/companion/product.json)。

工程是各板共用的 [`firmware/esp-idf/app`](../../../firmware/esp-idf/app/CMakeLists.txt)，S3 的依赖和 `sdkconfig` 默认值在 [`firmware/esp-idf/common/chips/esp32s3`](../../../firmware/esp-idf/common/chips/esp32s3)。

编译、烧录和实板记录见[板卡使用说明](../../../docs/boards/lckfb-szpi-esp32s3/README.md)。同一块板的 2.x 清单 [`boards/lckfb/esp32s3`](../esp32s3/README.md) 和 2.x 工程不动，两套各编各的。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S3，16 MB flash，8 MB 八线 PSRAM；3.0 用 ESP-IDF 6.1 |
| 屏 | 320×240 LCD，ST7789，SPI3（80 MHz，SPI 模式 2）；清单里 `kind` 用 `color-lcd` |
| 触摸 | FT5x06，I2C0 0x38 |
| 按键 | BOOT 键（GPIO0）作主按键 |
| 网络 | 芯片自带 Wi-Fi |
| 音频 | ES7210 四路麦克风采集 + ES8311 放音，功放在 PCA9557 上 |
| 摄像头 | DVP，GC2145/GC0308，320×240，软件编 MJPEG |
| 级别 | T2；状态 bring-up：没有发布固件 |

分区由 `wiring.s3.partition_layout` 声明为 `legacy-dual-ota`，和 2.0.0 起的 2.x 相同：`nvs` 0x9000、`phy_init` 0xf000、`otadata` 0x10000、`ota_0` 0x20000、`ota_1` 0x720000，两个槽各 7 MiB，引导程序打开回滚。只换应用时，配网和绑定保留。早期 3.0 开发版是单应用布局，两者的应用不能互刷。烧录步骤见板卡使用说明。

板表由 `board.json` 的 `wiring` 生成（`tools/generate_3_0_config.py`），每次构建重新生成，不入库；改接线只改 `board.json`。零件全部来自 `hal/drivers` 的可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| 屏 + 触摸 | `xiaotai/drivers/display_st7789.h`（SPI 彩屏公共部分 `display_spi_lcd.h`；ESP-IDF 自带的 ST7789 驱动） | MOSI 40、SCLK 41、DC 39，无复位脚；原生 240×320，反色 + 交换 xy + x 镜像得到 320×240；背光 GPIO42 低有效固定电平驱动（与 2.x 一致，避免与摄像头 XCLK 争用 LEDC）；触摸先 x 镜像再交换 |
| IO 扩展 | `hal/drivers/pca9557`，经 `hal/adapters/gpio_expander_pca9557.c` 接到 I2C0 | PCA9557（0x19）：IO0 屏片选（上电保持高电平未选中，待 SPI3 模式 2 建总线并完成 `panel_reset` 后拉低选中，与 2.x 一致）、IO1 功放（高开，音频驱动按需开关）、IO2 摄像头供电（低开，摄像头驱动按需开关）；三路开关共用一份输出状态，由适配层加锁后整字节写 |
| 音频 | `xiaotai/drivers/audio_es8311.h` 的 ES7210 模式（`adc_address` 0x41，功放走 `amp` 回调） | I2S0：MCLK 38、BCLK 14、WS 13、DIN 12、DOUT 45，16 kHz，MCLK 256 倍；ES8311 放音（标准模式，槽宽 32 位与采集共用 BCLK），ES7210 TDM 4 槽采集，线上顺序 MIC1、MIC3（回采参考）、MIC2、MIC4，MIC1/MIC2 固定增益 24 dB；功放开启后等 120 ms |
| 摄像头 | `xiaotai/drivers/camera_dvp.h` + `xiaotai/drivers/jpeg_encoder.h` | DVP：XCLK 5（20 MHz，LEDC 定时器 1 / 通道 1）、D0–D7 16/18/8/17/15/6/4/9、VSYNC 3、HREF 46、PCLK 7；GC2145 或 GC0308，QVGA YUV422，旋转 0；SCCB 借用 I2C0；供电走扩展器 IO2，上电后等 10 ms；帧缓冲 2 个放 PSRAM，DMA 单块上限 8 KB；软件 JPEG（4:2:0）出 MJPEG |
| 按键 | `xiaotai/drivers/button_gpio.h` | GPIO0，低有效，上拉，去抖 50 ms |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；没有启动器，不读别家存储 |

摄像头时钟保持 20 MHz：3.0 在这块板上验证远端出图（提交 `231222c3`）和实时查看（提交 `884f0778`）用的就是它，记录在 [#176](https://github.com/tangeai/xiaotai/issues/176)。2.x 用的 24 MHz 是在旧驱动、RGB565 下验证的，没有和 3.0 的驱动一起测过，改过去要重新上板。

板表的诊断回调（`xiaotai_hal_report()`）能列出 I2C0 上应答的地址和各零件的计数，但整机启动装配（`xiaotai_esp_app_start`）目前没有把它接到控制台：开机日志和 `AT+STATUS` 里都没有这几行，`AT+HAL` 也不存在。
