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

## 单板构建与验证包

在仓库根目录激活 ESP-IDF v6.1.1，按板卡指南取对应芯片的 [TiRTC 官方组件](../../../../net/rtc/sources.json)。构建按 `--tirtc-dir`、`XIAOTAI_TIRTC_DIR`、`tirtc-sdk/<组件 ID>` 的顺序选库。只做本地功能开发时可用 `--tirtc-dir=` 关闭自动选择。

以 CoreS3-Lite 的默认 `companion` 产品为例，每次构建使用新的或空的输出目录：

```sh
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
python3 tools/build.py --board m5stack-cores3-lite --out output/cores3
```

S3、P4、C3、C6 的仓内板卡在 Git 源码和产物核对通过后生成 `output/cores3/build/xiaotai_build_receipt.json`（路径随 `--out` 变化）。保留同次构建的 `project/` 和 `build/`。S31 保留出厂系统，不生成这类收据，按 [Mosaico 指南](../../../../docs/boards/espressif-esp-mosaico-v3/README.md)核对应用槽。

**有收据不等于可打包。** 验证包要求构建和打包时工作树干净、提交相同，根目录 [VERSION](../../../../VERSION) 为正式格式 `3.x.y` 且构建号为正。`-dev`、`-rc.N` 和隔离的 `--ota-validation` 构建不用于此流程。符合条件时，一次只选一块板，`--build-dir` 指向上一步的 **build 子目录**：

```sh
python3 tools/package_validation_firmware.py --board m5stack-cores3-lite --build-dir output/cores3/build
```

若构建时另选产品，打包时用 `--product products/<产品 ID>/product.json` 指向同一份清单。[打包工具](../../../../tools/firmware/esp_validation_package.py)核对收据、文件哈希、应用身份和分区布局，默认在 `output/validation/<版本>-candidate/<板卡 ID>/` 输出验证 ZIP，内含应用 BIN、ELF、`MANIFEST.json` 和 `README.txt`。它不是整片镜像或云端 OTA 包，不能从 `0x0` 写入；上板前须核对实际分区表和运行槽。
