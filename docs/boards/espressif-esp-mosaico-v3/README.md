# 乐鑫 ESP-Mosaico（ESP32-S31）· 3.0 共享工程

[返回开发板目录](../README.md)

`espressif-esp-mosaico-v3` 适用于核心板 V1.0 和 V1.2。启动时先探测接线再上电。**禁止整片擦除或从 `0x0` 写入。**

## 烧录

先备份并读回分区表，确认 `main_app`（`ota_0`）在 `0x210000`，容量足以容纳应用且不与 `assets` 重叠。板上实测过 `0x770000` 的槽，不能照搬工程表的 `0xdf0000`。从 [rc.4 发布页](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 选一个文件，按同页 SHA-256 核验。布局、版本或校验值不符时停止。

- **只写应用**。选 `v3.0.0-rc.4_espressif-esp-mosaico-v3_app.bin`。按住 BOOT 上电进入下载模式，用 esptool 仅写 `0x210000`，保留前 2 MiB 出厂系统和 `0x200000` 的共享 NVS（非易失存储）。使用 `--before no-reset` 和 `--after watchdog-reset`。
- **允许更新分区表**。只有兼容的 Vibe Mode 恢复系统（≥ 0.2.0）才能安装未签名的 `v3.0.0-rc.4_espressif-esp-mosaico-v3.irisfw`。安装器还会更新 `0x8000` 的分区表扇区。不要把它作为原始 BIN 写入。

重启后核对应用版本 `3.0.0-rc.4`（build 4）。只有一个应用槽，无法自动回退。启动失败时重新进入下载模式，用已备份的兼容应用恢复。

### 源码构建后只写应用

下列第一条命令也可用于安装前读回分区表。第二条只给[本地构建](#编译)打印写入计划。核对只有 `xiaotai_app.bin` 写入 `0x210000` 后才执行计划。

```sh
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py output/mosaico/build --project output/mosaico/project \
    --port <串口> --before no-reset --after watchdog-reset --board-partition-table board_pt.bin
```

不要执行全工程烧录或 `write-flash @flash_args`，以免覆盖出厂引导程序、分区表和启动记录。

实板上的做法（2026-12-16 实测）：先让芯片进下载模式，再连 ROM 的下载口烧写，命令里的 `--before default-reset` 换成 `--before no-reset`。原因是从下载口发 `default-reset` 会让板子重启回出厂系统，USB 设备随之换了一个，esptool 跟不上，连接中途报错（这一步不会写入任何数据）。进下载模式有两种办法：按住 BOOT 再开机；或者在出厂系统运行时，从它的 USB 串口发出 USB 转串口芯片式的“进下载”线路状态（RTS 抬起、DTR 拉低，再在 DTR 为高时放下 RTS）。下载口会以同一个 USB 序列号重新出现，串口名可能变化，要按序列号找。

## 首次使用

S31 的[默认构建配置](../../../firmware/esp-idf/common/chips/esp32s31/sdkconfig.defaults)未启用热点网页和串口配网。本机已有网络配置时优先使用；未保存配置且允许导入时，从 Vibe Mode 的 `sysmeta` 分区只读获取网络。

仓内 `companion` 产品的 480×480 方屏使用 [LVGL 伴侣入口](../../../firmware/esp-idf/common/xiaotai_esp_app/README.md)和 `lcd480-square`，与 480×320 横屏共用动态表情、状态栏和页面。首页左滑进入时钟，右滑返回。首次校时前显示 `--:--`，校时后按产品时区显示时间。

先用 `AT+HELP` 确认控制台支持哪些查询。可用时发 `AT+UI` 核对分辨率、主题和当前页面，用 `AT+UI PERF` 看刷新和错误计数。若无法联网，先回 Vibe Mode 确认保存的网络可用。

## 规格

| 项 | 内容 |
|---|---|
| 芯片 | ESP32-S31，16 MB Flash，16 MB 八线 PSRAM |
| 屏幕 | 480×480 AMOLED（CO5300，QSPI） |
| 触摸 | CST9217（核心板 V1.0）或 CST9220（V1.2） |
| 按键 | Function（主按键）、POWER、BOOT |
| 网络 | Wi-Fi |
| 级别 | T2 |

## 音视频参数

ES8311 编解码器，16 kHz。采集双声道：第一路麦克风，第二路回采播放声音，给回声消除用。没有摄像头。

## 环境与依赖

使用 ESP-IDF v6.1.1 和对应的 RISC-V 工具链。共享工程保留缓存仲裁器及 BBPLL 时钟恢复逻辑。TiRTC 使用官方 `esp32s31-idf6.1` 组件，启用后按其 ABI 选择 picolibc 和 1000 Hz 节拍。

## 原理图与硬件资料

硬件事实见 [`boards/espressif/esp-mosaico-v3/board.json`](../../../boards/espressif/esp-mosaico-v3/board.json) 与板级说明；原理图以乐鑫官方发布的 ESP-Mosaico 资料为准。

## 开发

产品选择在 [companion](../../../products/companion/product.json)；启动入口在 [ESP-IDF 共享工程](../../../firmware/esp-idf/app)，依赖锁和分区表在 [S31 芯片配置](../../../firmware/esp-idf/common/chips/esp32s31)。[板表](../../../boards/espressif/esp-mosaico-v3/board.json)与电源钩子随构建装配。

## 编译

```sh
. tools/activate_esp_idf.sh
python3 tools/tirtc_sources.py fetch esp32s31-idf6.1
python3 tools/build.py --board espressif-esp-mosaico-v3 --product companion --out output/mosaico \
    --tirtc-dir tirtc-sdk/esp32s31-idf6.1
```

输出目录须为空或尚不存在。固件为 `output/mosaico/build/xiaotai_app.bin`，工程在 `output/mosaico/project`。只验证本地功能时可略过 SDK 下载并显式传 `--tirtc-dir=`，此时不能验证实时通话。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
python3 tools/run_3_0_host_tests.py
```

## 排查

- 烧录后进不了小钛：确认只写了 `main_app`，并用了 `--after watchdog-reset`。
- 电脑上看不到 USB 设备：共享工程在应用启动前尝试打开 TinyUSB CDC；早期开机日志也可经 UART0（GPIO58/59）检查。回到下载模式：按住 BOOT 再开机。
- `set-target esp32s31` 报不认识目标：ESP-IDF 版本不是 6.1。

## 验证状态与已知限制

rc.4 已编译，待实板验证。以下记录只适用于切换共享工程前的固件。
- 实板（2026-12-16，核心板 V1.2，第一次烧写）：
  - 芯片：esptool 认出 ESP32-S31（revision v0.0），USB 模式 USB-OTG。
  - 板上分区表（只读 0x8000）：`main_app` 是 `ota_0 @ 0x210000`，与本工程一致。出厂布局比本工程的 `partitions.csv` 新一版：`main_app` 大小 0x770000（工程里写 0xdf0000），其后是 `assets`（spiffs，0x980000，0x680000）。基础版应用 0x3ba00 字节，远小于两者。
  - 应用超过 0x770000 就会写进 `assets`。先读回板上的分区表，用 `app_only_flash.py --board-partition-table` 核对目标槽偏移、容量、会不会写进相邻的 `assets`，魔数和 MD5 坏了也拒绝，拒绝时写明差多少字节（例如镜像 0x936677 对槽 0x770000：超 0x1c6677 字节）。
  - 烧写：固件 SHA-256 `b9238cfdcd66391fd5bfcff19e17ac2e1025475282bd5f8cb2428313bb6a7a2d`（240 KB），只擦写 0x210000–0x24bfff，写入 244224 字节，ROM 校验哈希一致；otadata 写前写后相同。前 2 MB 没有写入命令；整段哈希在两次测量之间变了，期间出厂系统运行过两次，写前没有分段基线，下一次进下载模式时按分区复核引导程序、分区表和 `vibe_mode`。
  - 运行：复位后电脑上不再出现这块板的 USB 设备，与“基础版没有 USB 控制台”一致；串口自测结果（`hal init`、能力核对、`self-test: 10/10`）**0 项取证**，要接 UART0 或给基础版加 USB 控制台后补。
  - 观察：esptool 把封装读成 NRV32、32 MB PSRAM，与上表“16 MB 八线 PSRAM”不一致；2.x 用同样的 PSRAM 配置在这块板上跑通过，待运行日志确认。
- 编译：ESP-IDF 6.1.0 编译通过（基础版，应用约 240 KB），尚未上板运行。
- 清单驱动与启动契约（2026-12-17，只编译、未上板）：
  - 组件列表、板包目录和需求位改由 `tools/generate_3_0_config.py` 从清单生成；需求位按清单是 0x0000023D（音频、屏、触摸、按键、网络），比手写版多了按键和网络。
  - ESP-IDF 6.1.0 干净树编译：0 告警，应用 276048 字节，SHA-256 `ca1c0021ee19e28189b682c177a67a05235d159de51cee050200775c8eea66c3`，0 个 TiRTC 符号；实际编进来的 3.0 组件只有 `main` 用到的 5 个。
  - ELF 核对：BBPLL 修复构造函数 `boot_contract_power_bbpll` 在 `.flash.init_array` 里（开机在 `app_main` 之前运行）；OTA 确认任务里调用了 `esp_ota_mark_app_valid_cancel_rollback`。
  - 没做的：这一版没有烧到板上，BBPLL 修复和 OTA 确认都还没有实板证据。
- AI 对话与 TiRTC 可选构建（2026-12-17，只编译、未上板）：
  - 结构：桌面样例的 AI 改由 `core/ai_chat` 管（开机自测 15 步）；开机打印 AI 交互方式，按需求位 0x0000023D 选出“屏+触摸”（`touch-full`，与产品清单一致）。
  - 默认构建（不含 TiRTC）：ESP-IDF 6.1.0 干净树，0 告警，应用 290080 字节，SHA-256 `0bde696bd4be201bc6396a2dddbdc8056040f0fa2a9486a1d6075ae218e93b47`，0 个 TiRTC 符号。
  - TiRTC 构建：官方组件仓提交 b17179ae 的 ESP32-S31 ESP-IDF 6.1 库（2.6.3，SHA-256 `223ca3a6…`，与官方契约一致），配置阶段 3 个文件哈希全部核对通过；ESP-IDF 6.1.0 干净树 0 告警，应用 729088 字节，SHA-256 `9b8c887c9a4d8249d62f90a090a791f1fe67e22d981d0df0965eb52d3a2392f6`。
  - ELF 核对：BBPLL 修复构造函数 `boot_contract_power_bbpll` 在 `.flash.init_array` 里；OTA 确认调用 `esp_ota_mark_app_valid_cancel_rollback`；TiRTC 的 `TiRtcInit`、`TiRtcUninit`、`TiRtcGetVersion` 链接进来，库内版本串 `v2.6.3`；FreeRTOS、C 库结构尺寸的编译期断言（`StaticTask_t` 100 字节等）通过。
  - 没做的：没有烧到板上（保留板上现有固件），TiRTC 探针、BBPLL 修复和 OTA 确认都还没有实板证据。
- 全外设与 3.0 全栈（2026-12-17，只编译、未上板）：
  - 板表接入全部零件（`hal/drivers` 的 CO5300 屏 + CST92xx 触摸、ES8311、Function 键、电源轨软启动、芯片自带 Wi-Fi），核心板 V1.0/V1.2 开机识别；Wi-Fi 由网络引擎（`net/`）直接驱动，不经协处理器；板子系统存在 `sysmeta` 的网络作只读后备。
  - `main` 跑与 P4 同一套板检和业务检查（屏、音频、按键、状态屏、通话、AI 对话、协议、PCMA 媒体、信令、多人对讲及其真麦媒体、网络与 HTTP、业务接口回环、现场诊断控制台）；生成器核对 `main` 要的组件都在清单生成的组件表里。
  - 默认构建（不含 TiRTC）：ESP-IDF 6.1.0 干净树，0 编译告警，应用 1530032 字节（0x1758b0），SHA-256 `373edd2c014ac0b27f100f7596060138f45b3384483c3fbf927c35a239e874c3`，0 个 TiRTC 符号；ST7796 驱动不编入（只编工程钉了原厂组件的屏驱动）。
  - TiRTC 构建（2.6.3，3 个官方文件哈希核对通过）：0 编译告警，应用 1864832 字节（0x1c7480），SHA-256 `9a0c667fed7894748027c5bf7d84ee87b41fdccabb5b20870bcee8b46ffe0372`；`tirtc_abi.c` 的结构尺寸断言编过。ESP-IDF 提示镜像比出厂系统的 `vibe_mode` 槽（0x1c0000）大，那个槽小钛不写，不影响 `main_app`。
  - ELF 核对：BBPLL 修复构造函数在 `.flash.init_array`；OTA 确认任务等 10000 ms 后调用 `esp_ota_mark_app_valid_cancel_rollback`；CO5300、ES8311、原生 Wi-Fi（`esp_wifi_init`）、网络引擎、现场诊断、状态面板、对讲媒体的符号都链接进来。
  - 分区：`app_only_flash.py --board-partition-table` 读本地留存的板上分区表核对，默认构建写进 `main_app @ 0x210000`（板上 0x770000，余 0x5fa750 字节），不碰其他分区。
  - 没做的：没有烧到板上，屏、触摸、音频、Wi-Fi 都还没有实板证据。
- 共享工程可自动探测 `tirtc-sdk/esp32s31-idf6.1`。开发验证包须同时指定 `--board` 与 `--build-dir` 并核验构建收据，不能当成整片镜像。
- 拼接模块（摄像头等）暂不使用。
