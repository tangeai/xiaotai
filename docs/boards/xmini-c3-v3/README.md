# Xmini-C3 V3 · 3.0 基础版（T1）

[返回开发板目录](../README.md)

板卡 ID：`xmini-c3-v3`。这是 Xmini-C3 V3 接线的 3.0 基础版清单，也是 3.0 的第一块 T1 板（极简小内存：ESP32-C3、没有 PSRAM、128×64 单色屏、一个按键）。**还没有发布固件，也还没有上板。**

## 烧录

板上的 USB 口接芯片的 USB Serial/JTAG，下载和控制台走同一个口。开发烧录只写应用槽 `factory`（0x10000），分区表与 2.x 一致，`nvs` 里的设置、配网和绑定保留：

```sh
python3 -m esptool --chip esp32c3 -p <串口> --after no-reset read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32c3/xmini-c3-xiaotai --port <串口> --protect-below 0x10000 --after hard-reset --board-partition-table board_pt.bin
# 打印：python -m esptool --chip esp32c3 -p <串口> ... write-flash 0x10000 <构建目录>/xmini_c3_xiaotai.bin
```

不要用 `idf.py flash` 或 `write-flash @flash_args`：它们会改写引导程序和分区表。板子跑飞时按住 BOOT 再上电进下载模式。

## 首次使用

开机后 OLED 显示设备状态，没有触摸，靠 BOOT 键和语音操作。

已有 Wi-Fi 记录时，设备先尝试连接。没有记录时，可连接名称以 `XiaoTai-` 开头的设备热点，打开 `http://192.168.6.1` 选择网络并提交密码。

也可以通过本机 USB 控制台发送 `AT+NET WIFI <网络名十六进制> <密码十六进制或 ->`，开放网络用 `-`。十六进制不是加密，不要把实际命令贴到日志或工单中。两种方式都待实板验证。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-C3，16 MB Flash，没有 PSRAM |
| 屏幕 | 128×64 单色 OLED（SSD1306，I2C） |
| 音频 | ES8311（I2C 0x18 或 0x19），一路麦克风 + 芯片回采，功放 GPIO10 |
| 按键 | BOOT（主按键） |
| 网络 | Wi-Fi |
| 没有 | 摄像头、触摸 |
| 级别 | T1 |

## 交互降级

共享产品 [`companion`](../../../products/companion/product.json) 按这块板的 T1 级别装配。交互自动降为 `display-key`（按键导航和语音），布局为 `compact`。生成器按以下规则裁剪：

- 单色小屏不采用大屏布局；无触摸就退到按键（P5）。
- T1 不带插件（P6）。
- 没有摄像头时，视频能力作为可选项会被省略；若产品声明为必需则拒绝生成（P4）。

## 音视频参数

| 项 | 参数 |
|---|---|
| 采集 | ES8311，16 kHz 16 位，I2S0 两槽（麦克风、芯片回采），麦克风 24 dB |
| 放音 | ES8311，16 kHz 16 位两槽；功放开启后等 120 ms |
| 视频 | 无：T1 不编摄像头组件（`xiaotai_hal_camera`）、视频编码和彩屏整帧缓冲 |

## 环境与依赖

ESP-IDF 6.1（RISC-V 工具链 esp-15.2.0_20251204）。依赖组件由 `main/idf_component.yml` 钉版本（`esp_codec_dev` 1.6.2、`mqtt` 1.1.0）。SSD1306 驱动是仓库自己的纯 C 零件（`hal/drivers`），不用原厂组件。可选的 TiRTC 用官方组件仓的 ESP-IDF 6.1 库 2.6.3（[`net/rtc/sources.json`](../../../net/rtc/sources.json) 的 `esp32c3-idf6.1`），只取包核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/xmini/c3-v3/board.json`](../../../boards/xmini/c3-v3/board.json) 与[板级说明](../../../boards/xmini/c3-v3/README.md)；接线沿用 2.x 板包的 V3 接线。

## 开发

产品选择在 [`products/companion/product.json`](../../../products/companion/product.json)；工程在 [`firmware/esp-idf/esp32c3/xmini-c3-xiaotai/`](../../../firmware/esp-idf/esp32c3/xmini-c3-xiaotai/README.md)，`main/` 只调用 ESP-IDF 各板共用的 L6 应用，不带板级钩子。

## 编译

```sh
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> set-target esp32c3
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> build
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> size-components
```

默认不含 TiRTC。要带 TiRTC，先取官方库，再用一个新的构建目录编译（会叠加 `sdkconfig.tirtc`，节拍换成 1000 Hz）：

```sh
python3 tools/tirtc_sources.py fetch esp32c3-idf6.1
idf.py -C firmware/esp-idf/esp32c3/xmini-c3-xiaotai -B <构建目录> -DIDF_TARGET=esp32c3 \
    -DSDKCONFIG=<构建目录>/sdkconfig -DXIAOTAI_TIRTC_DIR="$PWD/tirtc-sdk/esp32c3-idf6.1" build
```

这一档目前只能验证编译，还不能对话，原因见[内存账本](#内存与-flash-账本)。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/generate_3_0_config.py --all --check
python3 tools/run_3_0_host_tests.py
```

## 内存与 Flash 账本

ESP-IDF 6.1.0 干净树、默认构建（无 TiRTC，按体积优化）的 `idf.py size` / `size-components`（2026-12-18）：

| 项 | 字节 | 说明 |
|---|---|---|
| 静态 DRAM：`.data` + `.bss` | 13 436 + 42 504 = **55 940** | 全部组件合计 |
| IRAM 代码（C3 的 IRAM 与 DRAM 同一块 SRAM） | **50 750** | |
| DRAM 段合计 | 106 690 / 321 296（33.21%） | 剩 214 606 字节给堆、任务栈和 Wi-Fi 运行时 |
| Flash 代码 `.text` | **925 504** | |
| Flash 数据 `.rodata` 等 | **247 598** | |
| 整个镜像 | 1 237 074（`.bin` 0x12e1c0） | 应用槽 0xff0000，用了 7% |
| 其中 3.0 各层（`xiaotai_*`、板包、`main`） | DRAM 22 732，Flash 代码 153 548，Flash 数据 5 283 | 最大的是网络引擎（Flash 36 422）、端口层、共用 L6 应用（DRAM 4 341） |

配网开关对照（ESP-IDF 6.1.1，2026-12-26，不带 TiRTC）：启用热点网页和串口配网后，镜像 1 585 920 字节，DRAM 段占用由 154 236 增至 154 426 字节，链接区剩余 166 870 字节。这个数不包含运行时的热点、网页服务和连接开销，不能当作在线空闲堆。

通讯录默认留 16 个设备和 16 个微信联系人，约占 8.8 KB 静态内存。上限用构建选项 `XIAOTAI_DESK_CONTACTS_MAX` 调整（16～64，两类各算），每加 1 约多占 550 字节。

运行时内存很紧。开始一次对话估算至少要 52 KB（会话任务栈 12 KB、命令缓冲 16 KB、采音放音的任务栈和缓冲 24 KB），TiRTC 自己的线程和连接另算。联网在线后的余量待实板验证。

单色屏只占 1 KB 页缓冲（驱动里）加状态屏 8 行的 RGB565 条带（2 KB，运行时申请），没有整帧彩色缓冲。

## 排查

- 烧完看不到开机日志：控制台在 USB Serial/JTAG 口上，换口或重新插拔后再开串口。
- 日志出现 `hal live prepare failed: <错误码>`：板表没起来，网络、界面和串口命令都不会启动，这时发 AT 命令没有回应。先查 I2C0（SDA GPIO0、SCL GPIO1）的接线和供电：音频芯片 ES8311（地址 0x18 或 0x19）、OLED（0x3c 或 0x3d）任一个不应答都会这样。日志不会列出哪个地址有应答，要用仪器在这两根线上量。
- 串口能看日志、发命令没反应：等日志出现 `interactive console started (active=1)` 再发 `AT+HELP`，它会列出这版固件真有的命令。出现 `interactive console init failed` 时，屏和网络照常，只是没有串口命令。
- 没联网：发 `AT+NET`，`connected=1` 表示已连上，`state=unconfigured` 表示没有保存 Wi-Fi，`provisioning=1` 表示正在配网。
- 屏上下或左右颠倒：板表里的 `mirror_x` / `mirror_y` 按实板再定。
- 运行中内存不足：没有 PSRAM，发 `AT+MEM`，看 `kind=internal` 那行的 `min_free`，它是开机以来内部 RAM 的最低水位。

## 验证状态与已知限制

- 板卡清单 `status` 为 `bring-up`：不进下载页和发布资产。
- 只编译、未上板（2026-12-18）：ESP-IDF 6.1.0 干净树，0 编译告警；ES8311、SSD1306、状态面板、原生 Wi-Fi（`esp_wifi_init`）和共用 L6 应用都链接进来，摄像头、JPEG、H.264 和 PSRAM 初始化都没有编入。ESP-IDF 配置阶段另有 5 条它自己的组件校验提示（`esp_wifi` 与 `wpa_supplicant` 互用私有头文件），不是编译告警。
- 没有烧到板上，屏、音频、按键、Wi-Fi 都还没有实板证据；共用 L6 应用的整套检查在 320 KB 内部 RAM 上的运行时余量也待实测。
- 设备和微信联系人默认各留 16 个，按平台返回的顺序取前面的。没留下的联系人不能从这块板拨出；没留下的设备仍能打进来，来电显示它的设备号。
- 只支持 V3 接线；早期接线（功放在 flash 供电脚上）不支持。
- TODO：首次上板后补串口日志摘要、固件 SHA-256、`AT+MEM` 水位和功能矩阵。
