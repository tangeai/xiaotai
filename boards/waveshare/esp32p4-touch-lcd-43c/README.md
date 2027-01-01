# Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md)。按 `waveshare-esp32p4-touch-lcd-43c-v10` 选包，重启后核对 `3.0.0`（build 1000）。首启更新板载 C6 时切勿断电。

[中文详页](../../../docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md) · [English guide](../../../docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.en.md) · 固件版本与验证范围以详页为准。

> 请以完整型号（商品编号 33875）和 PCB（印刷电路板）V1.0 丝印核对硬件。

完整的环境、构建、烧录和验证步骤见
[板卡使用说明](../../../docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/README.md)。本页只记录板级清单职责。

当前工程使用 **ESP-IDF v6.1.1**；先在仓库根目录激活工具链，用 `idf.py --version` 核对后再构建。

## 构建与烧录

先拉取官方 ESP32-P4 TiRTC 预编译库（下载至被 `.gitignore` 忽略的 `tirtc-sdk/esp32p4-idf6.1`，
`tools/build.py` 会自动探测并接入；也可通过 `--tirtc-dir` 或环境变量 `XIAOTAI_TIRTC_DIR` 指定路径）：

```bash
python3 tools/tirtc_sources.py fetch esp32p4-idf6.1
. tools/activate_esp_idf.sh
python3 tools/build.py --board waveshare-esp32p4-touch-lcd-43c-v10 --out <构建输出目录>
```

本板采用 `factory-dual-ota` 分区布局（`factory` 位于 `0x10000`，`ota_0` 位于 `0x200000`，`ota_1` 位于 `0x930000`）。
`idf.py flash` / `app-flash` 将主应用 `xiaotai_app.bin` 写入 `ota_0 (0x200000)`。不带更新器的开发构建完整烧录时保留 `factory`，初始化 `otadata` 指向 `ota_0`。

发布构建必须用 `--factory-updater <c6-updater.img 路径>` 或板目录的 `factory/c6-updater.img` 提供 ESP32-C6 更新器；完整烧录会将它写入 `factory`。

构建完成后，在生成的 `<构建输出目录>/project` 中烧录并查看日志：

```bash
idf.py -C <构建输出目录>/project -B <构建输出目录>/build -p <串口> flash monitor
```

本板使用声明式板级清单 `board.json`（schema v2），构建入口为共享工程 `firmware/esp-idf/app`。
ST7701 MIPI-DSI 显示、GT911 触摸、ES7210 TDM4 + ES8311 音频、OV5647 MIPI-CSI 摄像头、
多按键（K2/K1/K3）与 ESP32-C6 Hosted SDIO 接线均由 `board.json` 声明并在构建时自动生成。
准确的硬件事实和证据等级记录在
[Hardware IR](../../../docs/boards/waveshare-esp32p4-touch-lcd-43c-v10/hardware-ir.json) 中。
