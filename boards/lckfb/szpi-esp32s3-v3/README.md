# 立创·实战派 ESP32-S3（320×240 彩屏）· 3.0 板卡清单

3.0 的 schema 2 板卡清单：只写硬件事实。产品选择（应用、交互、布局）在 [`products/szpi-s3-basic`](../../../products/szpi-s3-basic/product.json)。工程目录：[`firmware/esp-idf/esp32s3/szpi-s3-xiaotai`](../../../firmware/esp-idf/esp32s3/szpi-s3-xiaotai/README.md)。同一块板的 2.x 清单 [`boards/lckfb/esp32s3`](../esp32s3/README.md) 和 2.x 工程不动，两套各编各的。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S3，16 MB flash，8 MB 八线 PSRAM；3.0 用 ESP-IDF 6.1 |
| 屏 | 320×240 LCD，ST7789，SPI3（80 MHz，SPI 模式 2）；清单里 `kind` 用 `color-lcd` |
| 触摸 | FT5x06，I2C0 0x38 |
| 按键 | BOOT 键（GPIO0）作主按键 |
| 网络 | 芯片自带 Wi-Fi |
| 级别 | T2；状态 bring-up：只编译通过，还没上板 |

分区沿用 2.x 布局（nvs 0x9000、phy_init、factory 0x10000、xt_scratch），已配网、已绑定的板只换应用时数据保留；烧录只写应用槽（`tools/firmware/app_only_flash.py` 给出命令）。

板表：`board.c`（纯 C，`xiaotai/board_ops.h`），零件全部来自 `hal/drivers` 的可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| 屏 + 触摸 | `xiaotai/drivers/display_st7789.h`（SPI 彩屏公共部分 `display_spi_lcd.h`；ESP-IDF 自带的 ST7789 驱动） | MOSI 40、SCLK 41、DC 39，无复位脚；原生 240×320，反色 + 交换 xy + x 镜像得到 320×240；背光 GPIO42 低有效 5 kHz PWM；触摸先 x 镜像再交换 |
| IO 扩展 | `xiaotai/drivers/i2c_bus.h` 的 `xiaotai_i2c_bus_write` | PCA9557（0x19）：IO0 屏片选（低选中，开机后一直选中）、IO1 功放（高开，保持关）、IO2 摄像头供电（低开，保持关） |
| 按键 | `xiaotai/drivers/button_gpio.h` | GPIO0，低有效，上拉，去抖 50 ms |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；没有启动器，不读别家存储 |

还没接进板表的（后续单独接）：

- 音频：麦克风是 ES7210（0x41），喇叭是 ES8311，共用 I2S0（MCLK 38、BCLK 14、WS 13、DIN 12、DOUT 45），功放在 PCA9557 上。现有 `audio_es8311` 驱动是一颗芯片同时收发、功放走芯片管脚，需要先补 ES7210 采集和扩展器功放。
- 摄像头：DVP 接口 GC2145/GC0308（MJPEG）。核心层的 MJPEG 帧检查（`core/media` 的 `xiaotai/mjpeg.h`）和通话里的坏帧拒收已在主机上验过，板上的摄像头驱动还没接。

诊断（`AT+HAL`、开机 `xiaotai_hal_report()`）打印 I2C0 上应答的地址和各零件的计数。
