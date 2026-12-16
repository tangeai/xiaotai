# ESP32-S31 Mosaico · 3.0 基础版工程

板：[`boards/espressif/esp-mosaico-v3`](../../../../boards/espressif/esp-mosaico-v3/README.md) · 产品：[`products/mosaico-s31-basic`](../../../../products/mosaico-s31-basic/product.json)

现在是骨架：分区表和板级 `sdkconfig.defaults` 已经定下，`main/` 只有占位入口。3.0 各层（`port/` 的 ESP-IDF 实现、`common/`、`hal/`、`net/`）在板级样例那一步作为 ESP-IDF 组件接入，并在那一步第一次用 ESP-IDF 6.1 真编译、上板。

## 两条硬约束

1. **只用 ESP-IDF 6.1**：只有 6.1 认识 `esp32s31`。端口的 ESP-IDF 实现必须带上 `cache_arbiter.c`（缓存仲裁，链接时用 `-u xiaotai_port_cache_arbiter_link` 保住）。
2. **保留出厂系统**：`partitions.csv` 和出厂布局一字不差，前 2 MB 归板子自带的系统；小钛只装进 `main_app`（`ota_0`）。不要整片擦除或覆盖出厂分区。烧录后用看门狗复位回到应用：

```sh
esptool.py --chip esp32s31 --after watchdog-reset write-flash @flash_args
```
