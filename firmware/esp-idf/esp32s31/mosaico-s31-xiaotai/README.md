# ESP32-S31 Mosaico · 3.0 基础版工程

板：[`boards/espressif/esp-mosaico-v3`](../../../../boards/espressif/esp-mosaico-v3/README.md) · 产品：[`products/mosaico-s31-basic`](../../../../products/mosaico-s31-basic/product.json)

3.0 各层作为 ESP-IDF 组件接入（[`../../xiaotai_components.cmake`](../../xiaotai_components.cmake) 按 `xiaotai_*` 名登记），板包是 `boards/espressif/esp-mosaico-v3`。组件列表、板包目录、产品需求位和板名由 `tools/generate_3_0_config.py` 从板清单和产品清单生成到 `generated/`，不手写；列表是这块板能用的组件，ESP-IDF 只编 `main` 用到的那几个；生成器（含 `--check`）还核对 `main` 要的组件都在这张表里。开机流程、各项检查、状态屏和 AT 现场控制台是 ESP-IDF 各板共用的 L6 应用 [`../../common/xiaotai_esp_app`](../../common/xiaotai_esp_app/README.md)（和 P4 工程同一份），本工程的 `main/` 负责本板启动契约和 USB 控制台。

应用入口通过 TinyUSB 在 USB OTG 口启动单路 CDC（PID `0x4001`），将应用日志和 AT 收发接到同一端口。上电早期日志不经过该应用控制台。下载工具先让 DTR 低、RTS 高，再拉低 RTS：此时 DTR 高进入 ROM 下载，DTR 低正常重启。普通终端同时打开或关闭两条线不会触发。进入 ROM 后端口会重新枚举。

开机做这几件事：

0. 启动契约（`main/boot_contract.c`，装在板子自带系统下面的应用都要做）：
   - **BBPLL 开机修复**：板子的系统若用 ESP-IDF 6.2 的引导程序，它会关掉 BBPLL、留给应用自己打开；ESP-IDF 6.1 的应用不会去开，80/160/240 MHz 时钟不起，第一个用它的外设（UART0 更新寄存器）就卡死。构造函数在 `app_main` 之前照 6.2 的 `clk_ll_bbpll_enable()` 把它打开；已经开着就什么都不变。只在 ESP32-S31 且 ESP-IDF 低于 6.2 时编入。
   - **OTA 确认**：运行在 OTA 槽且镜像处于“待确认”时，10 秒后调用 `esp_ota_mark_app_valid_cancel_rollback()`，免得板子的系统把它回滚；不在 OTA 槽或已确认就什么都不写。开机打印 `boot contract: ...`。
1. 打印产品、板、级别和需求位（`manifest: ...`），`xiaotai_hal_init()` 启动板表（屏 CO5300 + 触摸 CST92xx、ES8311、Function 键、芯片自带 Wi-Fi，见[板卡说明](../../../../boards/espressif/esp-mosaico-v3/README.md)），打印板子身份和板级诊断；用 `xiaotai_hal_require()` 对照产品需要的能力，打印缺什么；
2. 零件检查（与 P4 同一套）：屏画测试图、亮度 100%、读一次触摸；音频读 400 ms 采集算各声道电平、功放关着写 200 ms 静音；主按键 200 ms 不碰无事件；
3. 打印 AI 对话的交互方式（由生成的需求位选出）；身份引擎（`core/identity`，只读）、网络引擎（`net/`，芯片自带 Wi-Fi，不经协处理器：本固件存的网络 → 板子系统存的网络 → 早期固件存的网络，都只读）、通话、AI 对话、多人对讲、桌面样例和信令桥作为框架模块启动；屏上显示 3.0 实时状态（`app/status_panel`）；
4. 业务检查（与 P4 同一套脚本）：桌面样例 20 步自测、通话仲裁、AI 对话、设备档案协议帧（`core/protocol`）、真麦克风经 PCMA 8k 回环通话（`core/media`）、信令桥与样例联系人（`core/bridge`、`core/contacts`）、多人对讲脚本、对讲真麦 PCMA 回环（按住说话、松手停、来电打断、挂断恢复）；
5. 网络检查：等到地址后核对设备指纹，经 `core/discovery` 和端口 HTTP 客户端只读 GET 服务列表 5 次，用发现的地址对本地回环服务跑业务接口自测（`net/api`，什么都不发给服务），再断开；随后信令检查（信封分类、建而不启动的在线状态客户端、回环 RTC 会话）和状态屏检查；
6. 现场诊断控制台：主任务留在控制台当只读诊断控制台，与 P4 同一份 `common/at` 的 `xiaotai/at_diag.h`，打印 `field console 0x0: AT | AT+HELP | AT+VERSION | AT+STATUS | AT+MEM | AT+HAL`：版本与构建号、状态、各开机阶段最低内部 RAM、需求与缺口掩码；只回计数、状态和掩码，没有写命令。

服务列表地址是 `menuconfig` 里的 `XIAOTAI_S31_DISCOVERY_URL`（默认产品正式地址，留空跳过 HTTP 检查）。基础版不编配网（门户和串口配网都关）。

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

## 打成板子官方的安装包（`app.irisfw`）

ESP-Mosaico 的 Vibe Mode 和乐鑫 ESP-Mosaico 工具安装的是 System Update 包（`esp-iris-system-update/0.2`，不签名）：一个 ZIP，只装第 5 版布局的分区表扇区（0x8000）和 `main_app` 的应用镜像（0x210000），引导程序和板子自带的系统不动。编完后：

```sh
python3 tools/firmware/irisfw_package.py <构建目录> --project firmware/esp-idf/esp32s31/mosaico-s31-xiaotai
```

脚本先照 `app_only_flash.py` 核对（编出的分区表等于 `partitions.csv`、应用在 2 MB 之上且装得下 `main_app`），再写 `<构建目录>/app.irisfw`：`manifest.json` 在前（规范 JSON：芯片号、Flash 大小、分区表扇区 SHA-256、各组件的偏移/大小/SHA-256），组件按文件名排，固定时间戳，同一次构建得到同样的字节。`--read <文件>` 只核对一个包并打印清单；`--minimum-recovery-version` 默认 `0.2.0`（板子系统的最低恢复版本）。纯标准库，Windows / Linux / macOS 都能跑。

乐鑫官方的校验在 [ESP-Mosaico Utils](https://github.com/esp-mosaico/esp-mosaico-utils) 的 `mosaico-tools/tools/mosaico_cli/ideas_firmware.py`（`validate_firmware`，经 ESP-Iris 的包读取器，需要 `cryptography`）；导出的包应得到 `valid`。

常驻在线后（TiRTC 构建、设备存了服务环境）这块板跑和 P4 同一套共享 L6 交互应用：AI 对话、设备互呼、对讲和中文触屏界面（480×480 方屏同一套布局按尺寸排）。板子没有摄像头，不做视频通话；工程没有固定 esp-sr，回声消除用空实现（`hal/drivers` 的 `echo_canceller_none.c`）。P2P 通话要的套接字数和 P4 一样设成 16。

首次全量烧录（擦掉 `nvs`、绑定要用新验证码重来）和保留 `nvs` 的开发烧录（只写应用槽）的区别，以及设备指纹为什么擦除前后不变，见[板卡说明](../../../../docs/boards/espressif-esp-mosaico-v3/README.md#首次全量烧录与保留-nvs-的开发烧录)。
