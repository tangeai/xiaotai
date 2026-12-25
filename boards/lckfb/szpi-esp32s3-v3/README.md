# 立创·实战派 ESP32-S3（320×240 彩屏）· 3.0 板卡清单

3.0 的 schema 2 板卡清单：只写硬件事实。共享产品清单（应用、交互偏好、可选功能）在 [`products/companion`](../../../products/companion/product.json)。工程目录：[`firmware/esp-idf/esp32s3/szpi-s3-xiaotai`](../../../firmware/esp-idf/esp32s3/szpi-s3-xiaotai/README.md)。同一块板的 2.x 清单 [`boards/lckfb/esp32s3`](../esp32s3/README.md) 和 2.x 工程不动，两套各编各的。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S3，16 MB flash，8 MB 八线 PSRAM；3.0 用 ESP-IDF 6.1 |
| 屏 | 320×240 LCD，ST7789，SPI3（80 MHz，SPI 模式 2）；清单里 `kind` 用 `color-lcd` |
| 触摸 | FT5x06，I2C0 0x38 |
| 按键 | BOOT 键（GPIO0）作主按键 |
| 网络 | 芯片自带 Wi-Fi |
| 音频 | ES7210 四路麦克风采集 + ES8311 放音，功放在 PCA9557 上 |
| 摄像头 | DVP，GC2145/GC0308，320×240，软件编 MJPEG |
| 级别 | T2；状态 bring-up：只编译通过，还没上板 |

分区是单应用布局（nvs 0x9000、phy_init、factory 0x10000、xt_scratch）。板上已是这张分区表时，只换应用会保留配网和绑定；2.0.0 起的 2.x 是双 OTA 布局（0x10000 为 otadata），两者的应用不能互刷；烧录只写应用槽（`tools/firmware/app_only_flash.py` 给出命令）。

板表：`board.c`（纯 C，`xiaotai/board_ops.h`），零件全部来自 `hal/drivers` 的可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| 屏 + 触摸 | `xiaotai/drivers/display_st7789.h`（SPI 彩屏公共部分 `display_spi_lcd.h`；ESP-IDF 自带的 ST7789 驱动） | MOSI 40、SCLK 41、DC 39，无复位脚；原生 240×320，反色 + 交换 xy + x 镜像得到 320×240；背光 GPIO42 低有效固定电平驱动（与 2.x 一致，避免与摄像头 XCLK 争用 LEDC）；触摸先 x 镜像再交换 |
| IO 扩展 | `xiaotai/drivers/i2c_bus.h` 的 `xiaotai_i2c_bus_write` | PCA9557（0x19）：IO0 屏片选（上电保持高电平未选中，待 SPI3 模式 2 建总线并完成 `panel_reset` 后拉低选中，与 2.x 一致）、IO1 功放（高开，音频驱动按需开关）、IO2 摄像头供电（低开，摄像头驱动按需开关）；板表在互斥锁保护下维护输出字节影子 `s_levels`，每次整字节写 |
| 音频 | `xiaotai/drivers/audio_es8311.h` 的 ES7210 模式（`adc_address` 0x41，功放走 `amp` 回调） | I2S0：MCLK 38、BCLK 14、WS 13、DIN 12、DOUT 45，16 kHz，MCLK 256 倍；ES8311 放音（标准模式，槽宽 32 位与采集共用 BCLK），ES7210 TDM 4 槽采集，线上顺序 MIC1、MIC3（回采参考）、MIC2、MIC4，MIC1/MIC2 固定增益 24 dB；功放开启后等 120 ms |
| 摄像头 | `xiaotai/drivers/camera_dvp.h` + `xiaotai/drivers/jpeg_encoder.h` | DVP：XCLK 5（20 MHz，LEDC 定时器 1 / 通道 1）、D0–D7 16/18/8/17/15/6/4/9、VSYNC 3、HREF 46、PCLK 7；GC2145 或 GC0308，QVGA YUV422，旋转 0；SCCB 借用 I2C0；供电走扩展器 IO2，上电后等 10 ms；帧缓冲 2 个放 PSRAM，DMA 单块上限 8 KB；软件 JPEG（4:2:0）出 MJPEG |
| 按键 | `xiaotai/drivers/button_gpio.h` | GPIO0，低有效，上拉，去抖 50 ms |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；没有启动器，不读别家存储 |

板表的诊断回调（`xiaotai_hal_report()`）能列出 I2C0 上应答的地址和各零件的计数，但整机启动装配（`xiaotai_esp_app_start`）目前没有把它接到控制台：开机日志和 `AT+STATUS` 里都没有这几行，`AT+HAL` 也不存在。
