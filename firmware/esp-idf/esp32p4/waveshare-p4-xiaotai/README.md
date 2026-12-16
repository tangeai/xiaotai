# 微雪 ESP32-P4 3.5 寸屏 · 3.0 基础版工程

板：[`boards/waveshare/p4-rev3-v3`](../../../../boards/waveshare/p4-rev3-v3/README.md) · 产品：[`products/waveshare-p4-basic`](../../../../products/waveshare-p4-basic/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记 `port/`、`common/framework`、`hal/`、`core/desk`、`app/desk_console`），板包是 `boards/waveshare/p4-rev3-v3`。和 Windows 样例、ESP32-S31 工程用同一份 L1～L5 源码。开机做三件事，全部打到 UART0（板上 USB 转串口，115200）：

1. `xiaotai_hal_init()` 启动板表，打印板子身份和板级诊断；
2. 用 `xiaotai_hal_require()` 对照产品需要的能力，打印缺什么（屏、触摸和音频都已接入，现在报 `met, missing 0x0`）；
3. 打开屏，按条带刷一帧测试画面，打开背光，轮询一次触摸，打印每步结果；再打开麦克风，丢掉起始暂态后采 400 ms，按声道打印 RMS 和峰峰值，然后功放关着写 200 ms 静音，打印读写错误、溢出和欠载；
4. 启动框架，跑桌面样例的 10 步自测（和 Windows 样例同一段脚本），打印 `xiaotai 3.0 basic self-test: n/10`，再打印内部 RAM 和 PSRAM 的空闲水位。

不含 TiRTC，不连网。屏驱动用 Espressif 组件库的 `esp_lcd_st7796`，音频用 `esp_codec_dev`（`main/idf_component.yml` 固定 1.5.0 和 1.6.2，`dependencies.lock` 记哈希）。

## 两条硬约束

1. **ESP-IDF 6.1 要带缓存仲裁修正**：6.1 把 P4 共享的 L1 数据缓存仲裁设成会活锁的模式（esp-idf issue 19369），开机可能停在访问异常。端口的 ESP-IDF 实现里 `cache_arbiter.c` 开机改回轮询，链接时用 `-u xiaotai_port_cache_arbiter_link` 保住。
2. **只写应用槽**：`partitions.csv` 与板上已有布局一字不差；`nvs`（设置、Wi-Fi、绑定）在应用槽下面，不擦不写。**不要用 `idf.py flash`、`erase-flash` 或 `write-flash @flash_args`**。这次编出的引导程序不烧（只为装进分区表前的 0x6000，把引导程序日志调到 warning）。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> set-target esp32p4
idf.py -C firmware/esp-idf/esp32p4/waveshare-p4-xiaotai -B <构建目录> build
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32p4/waveshare-p4-xiaotai \
    --port <串口> --protect-below 0x10000 --after hard-reset
```

`app_only_flash.py` 只检查、不烧录：核对编出的分区表与 `partitions.csv` 一致、应用落在 0x10000 起的 `factory` 槽且装得下，然后打印只写应用槽的 esptool 命令。板上 USB 转串口接着 EN 和 BOOT，esptool 自己能进下载模式，不用按键。
