# 共享工程的芯片配置

[`tools/build_3_0.py`](../../../../tools/build_3_0.py) 按 `board.json` 的 `target` 从这里取一份芯片配置，和 [`firmware/esp-idf/app`](../../app/CMakeLists.txt) 一起放进构建输出目录。同一芯片的各块板共用一份，板子之间的差异写在各自的 `board.json`，由生成器写进 `generated/`，不在这里分叉。

| 文件 | 内容 |
|---|---|
| `main/idf_component.yml`、`dependencies.lock` | 组件版本和锁定的哈希 |
| `sdkconfig.defaults` | 芯片级默认配置。生成器写出的 `generated/*.defaults` 排在它后面，同名项以后者为准 |
| `sdkconfig.tirtc` | 只在带 TiRTC 的构建里叠加，放在最后。没有这个文件的芯片不支持带 TiRTC 构建 |
| `partitions.csv` | 默认分区表。`board.json` 声明了 `wiring.p4.partition_layout` 或 `wiring.s3.partition_layout` 的板改用生成的分区表 |
| `main/Kconfig.projbuild` | 开机联网检查用的服务发现地址 |

芯片和配置目录的对应关系见 [`tools/generate_3_0_config.py`](../../../../tools/generate_3_0_config.py) 的 `ESP_IDF_PROFILES`。

## 使用者

| 配置 | 板子 |
|---|---|
| `esp32c3` | [Xmini-C3 V3](../../../../boards/xmini/c3-v3/README.md)（使用[默认分区表](esp32c3/partitions.csv)，单应用槽 `factory` 位于 `0x10000`） |
| `esp32c6` | [微雪 C6 1.8 寸 AMOLED V2](../../../../boards/waveshare/esp32-c6-touch-amoled-1-8-v2/README.md)（用这里的分区表） |
| `esp32p4` | [微雪 P4 3.5 寸](../../../../boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5/README.md)（用这里的分区表）、[微雪 P4 4.3 寸](../../../../boards/waveshare/esp32p4-touch-lcd-43c/README.md)（分区表由 `factory-dual-ota` 生成） |
| `esp32s3` | [立创实战派 ESP32-S3](../../../../boards/lckfb/szpi-esp32s3/README.md)、[M5Stack CoreS3-Lite](../../../../boards/m5stack/cores3-lite/README.md)（两板均由 `legacy-dual-ota` 生成分区表，不使用这里的单槽表） |
| `esp32s31` | [乐鑫 ESP-Mosaico](../../../../boards/espressif/esp-mosaico-v3/README.md)（保留出厂系统，仅使用 `main_app` 槽） |

改 `esp32p4` 会同时影响这两块板，两块都要重新编译。
