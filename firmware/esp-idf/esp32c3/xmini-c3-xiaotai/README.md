# Xmini-C3 V3 · 3.0 基础版工程（T1）

板：[`boards/xmini/c3-v3`](../../../../boards/xmini/c3-v3/README.md) · 产品：[`products/companion`](../../../../products/companion/product.json) · 使用说明与内存账本：[`docs/boards/xmini-c3-v3`](../../../../docs/boards/xmini-c3-v3/README.md)

3.0 的第一个 T1 工程：ESP32-C3、没有 PSRAM。3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记），板包是 `boards/xmini/c3-v3`。组件列表、板包目录、产品需求位和板名由 `tools/generate_3_0_config.py` 从板清单和产品清单生成到 `generated/`，不手写。开机流程、各项检查、状态屏和 AT 现场控制台是 ESP-IDF 各板共用的 L6 应用 [`../../common/xiaotai_esp_app`](../../common/xiaotai_esp_app/README.md)（和 P4、S31、S3 工程同一份），本工程的 `main/` 不带板级钩子。

需求位按清单是 0x0000022D（麦克风、喇叭、屏、按键、网络）：产品选 `call` 和 `ai_talk`，交互配置档 `display-key`、布局 `compact`、开语音控制。T1 的裁剪靠清单生成，不靠条件编译：

- 板子没有摄像头，生成的组件表里没有 `xiaotai_hal_camera`，视频编码和摄像头驱动都不进构建；
- 128×64 单色屏走状态面板的精简排版，SSD1306 零件对上按 RGB565 收、自己只留 1 KB 单色页缓冲，没有整帧彩色缓冲；
- 没有 PSRAM：`sdkconfig.defaults` 不开 SPIRAM，按体积优化，Wi-Fi 收包缓冲和 IRAM 优化与 2.x 板一致地收紧；
- 产品不带插件（T1 一律不带，清单检查 P6 拦）。

服务列表地址是 `menuconfig` 里的 `XIAOTAI_C3_DISCOVERY_URL`（默认产品正式地址，留空跳过 HTTP 检查）。默认启用热点网页和串口配网，控制台走芯片的 USB Serial/JTAG。已有 `sdkconfig` 的工程需要确认 `XIAOTAI_NET_PROVISION_PORTAL` 和 `XIAOTAI_NET_PROVISION_SERIAL` 都已开启。可选的 TiRTC 构建和内存账本见[使用说明](../../../../docs/boards/xmini-c3-v3/README.md#编译)。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> set-target esp32c3
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> build
python3 -m esptool --chip esp32c3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32c3/xmini-c3-xiaotai --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

分区表与 2.x 一字不差（`nvs` 0x9000、`phy_init` 0xf000、`factory` 0x10000 到 flash 末尾）；`app_only_flash.py` 只检查、不烧录，核对后打印只写 `factory`（0x10000）的 esptool 命令，`nvs` 里的配网和绑定保留。**不要用 `idf.py flash`**：它会改写引导程序和分区表。
