# 立创·实战派 ESP32-S3 · 3.0 基础版工程

板：[`boards/lckfb/szpi-esp32s3-v3`](../../../../boards/lckfb/szpi-esp32s3-v3/README.md) · 产品：[`products/companion`](../../../../products/companion/product.json)

同一块板的 2.x 工程 `../lckfb-esp32s3-xiaotai` 和 2.x 构建脚本不动，本工程单独编。

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记），板包是 `boards/lckfb/szpi-esp32s3-v3`。组件列表、板包目录、产品需求位和板名由 `tools/generate_3_0_config.py` 从板清单和产品清单生成到 `generated/`，不手写；生成器（含 `--check`）还核对 `main` 要的组件都在这张表里。开机流程、状态屏和 AT 控制台是 ESP-IDF 各板共用的 L6 应用 [`../../common/xiaotai_esp_app`](../../common/xiaotai_esp_app/README.md)（和 P4、S31 工程同一份），本工程的 `main/` 只调用它的启动入口，不带板级钩子。

需求位按清单是 0x0000033D（麦克风、喇叭、屏、触摸、按键、摄像头、网络）：装配结果含 `ai_talk`、`call` 和 `video_call`，开语音控制。音频是 ES7210 采集 + ES8311 放音，功放在 IO 扩展器上。

摄像头沿用 2.x 的两条经验：`sdkconfig.defaults` 关 `CAMERA_PSRAM_DMA`（驱动里有编译期检查），帧缓冲放 PSRAM；传感器只编 GC2145 与 GC0308。DMA 单块封顶 8 KB（`CAMERA_DMA_BUFFER_SIZE_MAX`）是 3.0 为给通话省内部内存加的，由主机用例锁住。打开后若首帧等待超时，断电重开一次；再次超时、其他错误或中途丢帧不重试。

服务列表地址是 `menuconfig` 里的 `XIAOTAI_S3_DISCOVERY_URL`（默认产品正式地址，留空跳过 HTTP 检查）。基础版不编配网（门户和串口配网都关）。控制台走芯片的 USB Serial/JTAG。

TiRTC 默认不带。可选的 TiRTC 构建取官方组件仓固定提交里的 ESP-IDF 6.1 库（[`net/rtc/sources.json`](../../../../net/rtc/sources.json) 的 `esp32s3-idf6.1`，按 picolibc、1000 Hz、PSRAM 原子操作软件实现编），文件只放在 git 忽略的 `tirtc-sdk/`：

```bash
python3 tools/tirtc_sources.py fetch esp32s3-idf6.1
idf.py -C firmware/esp-idf/esp32s3/szpi-s3-xiaotai -B <构建目录> -DXIAOTAI_TIRTC_DIR=<仓库>/tirtc-sdk/esp32s3-idf6.1 build
```

打开后叠加 `sdkconfig.tirtc`，配置阶段核对文件哈希、芯片、ESP-IDF 版本、节拍和 C 库，编译期核对 FreeRTOS 结构尺寸。已有网络和绑定时，共享应用还会读取设备环境，登录、保持在线并加载联系人。不带配网入口的诊断构建不会把借用的网络自动复制到连接历史。

等到日志出现 `interactive console started (active=1)` 后，用 `AT+HELP` 列出本固件真有的命令，再查 `AT+STATE`、`AT+NET` 和 `AT+MEM`；控制台没有 `AT+HAL`、`AT+UI`，画面只能看实屏。低音量下用 `AT+AI START`、`AT+AI STOP` 验证语音（要 TiRTC 构建），再用 `AT+AI` 看 `rounds` 和 `last_failures`。单有开场白不代表识别了提问。

## 编译与烧录命令

```sh
idf.py -C firmware/esp-idf/esp32s3/szpi-s3-xiaotai -B <构建目录> set-target esp32s3
idf.py -C firmware/esp-idf/esp32s3/szpi-s3-xiaotai -B <构建目录> build
python3 -m esptool --chip esp32s3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32s3/szpi-s3-xiaotai --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
```

分区表是单应用布局（`nvs` 0x9000、`phy_init`、`factory` 0x10000、`xt_scratch`），`nvs` 和 `phy_init` 的位置与 2.x 相同，应用区不同：2.0.0 起的 2.x 在 0x10000 放 `otadata`、0x20000 起放 `ota_0`，那样的板会被工具拒绝，不能只换应用；`app_only_flash.py` 只检查、不烧录，核对后打印只写 `factory`（0x10000）的 esptool 命令，`nvs` 里的配网和绑定保留。**不要用 `idf.py flash`**：它会改写引导程序和分区表。
