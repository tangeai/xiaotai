# GUITION JC1060F570C

7 寸 1024×600 触摸屏开发板，模组 ESP32-S31-WROOM-3-N16R16V（16 MB Flash / 16 MB PSRAM），没有摄像头。
完整的烧录、首次使用、编译和排查步骤见[开发板指南](../../../docs/boards/guition-jc1060f570c/README.md)。

这块板属于小钛 ESP32 线（`firmware/xiaotai-esp32`）。本目录只登记板卡清单；
引脚、外设和板级代码在那条线自己的板包
[`boards/guition/jc1060f570c/`](../../../firmware/xiaotai-esp32/boards/guition/jc1060f570c/README.md)，
产品功能由 [`products/xiaotai-jc1060f570c/product.json`](../../../firmware/xiaotai-esp32/products/xiaotai-jc1060f570c/product.json) 选择。

## 编译

先激活 ESP-IDF **v6.1.0**，再在仓库根目录执行：

    python3 tools/build.py --board guition-jc1060f570c

它转调 `firmware/xiaotai-esp32` 里的编译入口，产物在
`firmware/xiaotai-esp32/build/xiaotai-jc1060f570c/sdk-firmware-idf6.1/`。
