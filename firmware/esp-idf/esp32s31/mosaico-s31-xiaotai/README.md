# ESP32-S31 Mosaico · 3.0 基础版工程

板：[`boards/espressif/esp-mosaico-v3`](../../../../boards/espressif/esp-mosaico-v3/README.md) · 产品：[`products/mosaico-s31-basic`](../../../../products/mosaico-s31-basic/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记 `port/`、`common/framework`、`hal/`、`core/desk`、`app/desk_console`），板包是 `boards/espressif/esp-mosaico-v3`。开机做三件事，全部打到串口：

1. `xiaotai_hal_init()` 启动板表，打印板子身份和板级诊断；
2. 用 `xiaotai_hal_require()` 对照产品需要的能力，打印缺什么（零件驱动还没接入，现在会如实报缺音频、屏和触摸）；
3. 启动框架，跑桌面样例的 10 步自测（和 Windows 样例同一段脚本），打印 `xiaotai 3.0 basic self-test: n/10`。

不含 TiRTC：ESP32-S31 在 TiRTC 官网还没有包（[`net/rtc/sources.json`](../../../../net/rtc/sources.json)）。

## 两条硬约束

1. **只用 ESP-IDF 6.1**：只有 6.1 认识 `esp32s31`（预览目标，`set-target` 要加 `--preview`）。端口的 ESP-IDF 实现带上 `cache_arbiter.c`（缓存仲裁，链接时用 `-u xiaotai_port_cache_arbiter_link` 保住）。
2. **保留出厂系统**：`partitions.csv` 和出厂布局一字不差，前 2 MB（引导程序 0x2000、分区表 0x8000、otadata 0x9000、出厂应用）归板子自带的系统；小钛只写 `main_app`（`ota_0`，0x210000）。**不要用 `idf.py flash` 或 `write-flash @flash_args`**：它们会把这次编出的引导程序、分区表和 otadata 写进前 2 MB。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai -B <构建目录> --preview set-target esp32s31
idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai -B <构建目录> build
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32s31/mosaico-s31-xiaotai --port <串口>
```

`app_only_flash.py` 只检查、不烧录：核对编出的分区表与 `partitions.csv` 一致、应用落在 0x200000 之上的应用槽且装得下，然后打印只写应用槽的 esptool 命令（`--after watchdog-reset`）。板子当前跑的若不是小钛，先按住 BOOT 再开机进下载模式。
