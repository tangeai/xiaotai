# ESP32-S31 Mosaico · 3.0 基础版工程

板：[`boards/espressif/esp-mosaico-v3`](../../../../boards/espressif/esp-mosaico-v3/README.md) · 产品：[`products/mosaico-s31-basic`](../../../../products/mosaico-s31-basic/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记 `port/`、`common/framework`、`hal/`、`core/desk`、`app/desk_console`），板包是 `boards/espressif/esp-mosaico-v3`。组件列表、板包目录、产品需求位和板名由 `tools/generate_3_0_config.py` 从板清单和产品清单生成到 `generated/`，不手写；列表是这块板能用的组件，ESP-IDF 只编 `main` 用到的那几个。开机做这几件事，全部打到串口：

0. 启动契约（`main/boot_contract.c`，装在板子自带系统下面的应用都要做）：
   - **BBPLL 开机修复**：板子的系统若用 ESP-IDF 6.2 的引导程序，它会关掉 BBPLL、留给应用自己打开；ESP-IDF 6.1 的应用不会去开，80/160/240 MHz 时钟不起，第一个用它的外设（UART0 更新寄存器）就卡死。构造函数在 `app_main` 之前照 6.2 的 `clk_ll_bbpll_enable()` 把它打开；已经开着就什么都不变。只在 ESP32-S31 且 ESP-IDF 低于 6.2 时编入。
   - **OTA 确认**：运行在 OTA 槽且镜像处于“待确认”时，10 秒后调用 `esp_ota_mark_app_valid_cancel_rollback()`，免得板子的系统把它回滚；不在 OTA 槽或已确认就什么都不写。开机打印 `boot contract: ...`。
1. 打印产品、板、级别和需求位（`manifest: ...`），`xiaotai_hal_init()` 启动板表，打印板子身份和板级诊断；
2. 用 `xiaotai_hal_require()` 对照产品需要的能力，打印缺什么（零件驱动还没接入，现在会如实报缺音频、屏、触摸、按键和网络）；
3. 打印 AI 对话的交互方式（`ai chat: touch-screen (profile touch-full, ...)`，由生成的需求位选出）；启动框架，跑桌面样例的 20 步自测（和 Windows 样例同一段脚本，由 JSON 协议帧 `core/protocol` 驱动；AI 对话 `core/ai_chat`，通话模块 `core/call` 走 `net/rtc` 的回环后端，通话媒体走 `core/media` 的 PCMA 8k 桥），打印 `xiaotai 3.0 basic self-test: n/20`；再跑 11 步信令自测（`core/bridge` 进程内，`core/contacts` 的样例联系人，设备档案带本构建的 `PROJECT_VER`，即仓库根 `VERSION`），打印 `xiaotai 3.0 signalling self-test: n/11 (firmware 3.0.0-dev)`；再跑 16 步多人对讲自测（`core/intercom`，与通话、AI 对话共用一份音频租约），打印 `xiaotai 3.0 intercom self-test: n/16`；
4. 现场诊断控制台：自测跑完后主任务留在控制台（TinyUSB CDC）当只读诊断控制台，与 P4 同一份 `common/at` 的 `xiaotai/at_diag.h`，打印 `field console 0x0: AT | AT+HELP | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL`：版本与构建号、状态、各开机阶段最低内部 RAM（这里标一个 `self-test` 阶段）、需求与缺口掩码；只回计数、状态和掩码，没有写命令。UART0 照旧只出开机日志。

TiRTC 默认不带。可选的 TiRTC 构建取官方组件仓固定提交里的 ESP-IDF 6.1 库（[`net/rtc/sources.json`](../../../../net/rtc/sources.json) 的 `esp32s31-idf6.1`，按 picolibc、1000 Hz 编），文件只放在 git 忽略的 `tirtc-sdk/`：

```bash
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
idf.py --preview -DXIAOTAI_TIRTC_DIR=<仓库>/tirtc-sdk/esp32s31-idf6.1 build
```

打开后叠加 `sdkconfig.tirtc`（1000 Hz 节拍），配置阶段核对文件哈希、芯片、ESP-IDF 版本、节拍和 C 库，编译期核对 FreeRTOS 结构尺寸；开机自测后多一行 `tirtc check`（只初始化再释放，不启动、不连服务器、不呼叫）。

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

首次全量烧录（擦掉 `nvs`、绑定要用新验证码重来）和保留 `nvs` 的开发烧录（只写应用槽）的区别，以及设备指纹为什么擦除前后不变，见[板卡说明](../../../../docs/boards/espressif-esp-mosaico-v3/README.md#首次全量烧录与保留-nvs-的开发烧录)。
