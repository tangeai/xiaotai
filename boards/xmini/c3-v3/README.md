# Xmini-C3 V3（128×64 单色屏）· 3.0 板卡清单

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/xmini-c3-v3/README.md)。按 `xmini-c3-v3` 选包，重启后核对 `3.0.0`（build 1000）。

[中文详页](../../../docs/boards/xmini-c3-v3/README.md) · [English guide](../../../docs/boards/xmini-c3-v3/README.en.md) · 固件版本与验证范围以详页为准。

3.0 的 schema 2 板卡清单只写硬件事实。使用 [companion 产品清单](../../../products/companion/product.json)、[ESP-IDF 共享工程](../../../firmware/esp-idf/app/CMakeLists.txt) 和 [ESP32-C3 芯片配置](../../../firmware/esp-idf/common/chips/esp32c3/sdkconfig.defaults)。

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-C3，16 MB flash，**没有 PSRAM**；3.0 用 ESP-IDF 6.1 |
| 内部 RAM | [芯片手册](https://documentation.espressif.com/esp32-c3_datasheet_en.pdf#page=34)列出 400 KiB SRAM，其中 16 KiB 用作缓存。清单计主 D/IRAM 384 KiB，不含独立 RTC 内存；这是容量，不是运行时可用堆。 |
| 屏 | 128×64 单色 OLED，SSD1306，I2C；清单里 `kind` 用 `text-oled` |
| 音频 | ES8311 一颗收发：一路麦克风 + 芯片回采，喇叭经功放 |
| 按键 | BOOT 键（GPIO9）作主按键 |
| 网络 | 芯片自带 Wi-Fi |
| 没有 | 摄像头、触摸 |
| 级别 | T1，无外部运行内存 |

详页所列的整片包从 `0x0` 写入，会覆盖 NVS（非易失存储）。先备份，写完重新配网、绑定。

### 历史记录

历史候选版 rc.4 跳过了语音测试。

仅开发升级可按下述方法保留存储区。先确认分区与旧布局一致（`nvs` 在 `0x9000`、`phy_init` 在 `0xf000`），再用本地构建的应用单独写 `factory`（`0x10000`）。

**升级前先核对云环境。** 如果在 0.5.5 切过云环境，3.0 不沿用该选择，而是使用固件内置的服务地址。云环境不一致可能丢失绑定，请使用与原设备环境一致的固件。

只写应用槽不等于运行时不写 NVS。启用配网后，设备连上已保存的网络也可能更新 3.0 的 Wi-Fi 历史记录。做升级回退对照前请先备份，备份含网络凭据，不要公开。

按[使用说明](../../../docs/boards/xmini-c3-v3/README.md#编译)生成工程并完成备份后，先读回分区表，再检查应用写入计划。第二条命令只打印计划，不执行写入。布局不符时停止，不要改用整片烧录。

```sh
python3 -m esptool --chip esp32c3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建输出目录>/build --project <构建输出目录>/project --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

## 从 0.5.5 升级

3.0 之前的固件（0.5.5）把数据存在 `nvs` 的 `xmini` 命名空间，和 3.0 的默认位置不同。`board.json` 的 `migration.legacy_storage` 写明了这些位置，取自 [0.5.5 的产品清单](https://github.com/tangeai/xiaotai-esp32/blob/v0.5.5/products/xiaotai-xmini-c3-v3/product.json)：

| 数据 | 老固件的存法 | 3.0 的处理 |
|---|---|---|
| 设备绑定 | `identity`，一整条 322 字节；绑定时用小写冒号的设备指纹，client_id 前缀是 `c3` | 沿用同一条记录和同样的指纹、前缀。记录读不懂时不会重新绑定，也不会覆盖它 |
| Wi-Fi | `wifi`，一整条 98 字节 | 只读，不改写 |

只换应用、不擦 `nvs` 时，绑定留在原处，退回 0.5.5 仍能读到。早先用过 3.0 开发版并在上面绑定的板，绑定存在 3.0 的默认位置，换到这一版后要重新绑定。升级和退回都待实板验证。

## 板表

构建时从 `board.json` 的 `wiring` 生成 `<构建输出目录>/project/generated/xiaotai_board_gen.c`（纯 C，`xiaotai/board_ops.h`），不在仓库中保存生成物。零件全部来自 `hal/drivers` 的可复用驱动：

| 零件 | 驱动 | 板级事实 |
|---|---|---|
| I2C 总线 | `xiaotai/drivers/i2c_bus.h` | I2C0：SDA 0、SCL 1，400 kHz，内部上拉；编解码器和屏共用 |
| 屏 | `xiaotai/drivers/display_ssd1306.h` | 地址 0x3C 或 0x3D（哪个应答用哪个），横纵都镜像；对上按 RGB565 收，驱动里转成 1 KB 单色页缓冲，按亮度过半点亮 |
| 音频 | `xiaotai/drivers/audio_es8311.h` | 地址 0x18 或 0x19（哪个应答用哪个）；I2S0：MCLK 8、BCLK 7、WS 5、DIN 6、DOUT 4，16 kHz，MCLK 256 倍；功放 GPIO10 高开，开启后等 120 ms；麦克风 24 dB |
| 按键 | `xiaotai/drivers/button_gpio.h` | GPIO9，低有效，上拉，去抖 80 ms（BOOT 触点按住时会短暂断开 30 ms 以上，不能算成两次） |
| 网络 | `xiaotai/drivers/network_wifi.h` | 芯片自带 Wi-Fi，由网络引擎（`net/`）驱动；没有启动器。3.0 自己还没存过网络时，读 0.5.5 存的 `wifi`，只读不改写（见「从 0.5.5 升级」） |

只支持 V3 接线。2.x 板包读 `VDD_SPI_AS_GPIO` eFuse 兼容的早期接线（I2C 3/4、功放在 flash 供电脚 GPIO11）不在这张板表里。

板表的诊断回调（`xiaotai_hal_report()`）能列出 I2C0 上应答的地址和各零件的计数，但整机启动装配（`xiaotai_esp_app_start`）没有调用它：开机日志里没有这几行，也没有 `AT+HAL` 命令。排查步骤见[使用说明](../../../docs/boards/xmini-c3-v3/README.md#排查)。
