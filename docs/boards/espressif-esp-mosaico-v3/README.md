# 乐鑫 ESP-Mosaico（ESP32-S31）· 3.0 基础版

[返回开发板目录](../README.md)

板卡 ID：`espressif-esp-mosaico-v3`。这是 3.0 基础版的首块硬件样例，**还没有发布固件**。2026-12-16 做了第一次实板烧写（只写应用槽，见文末验证状态）；开机自测的串口结果还没有取到，使用步骤仍以后续实板验证为准。

## 烧录

板上唯一的 USB 口接芯片的 USB 2.0 OTG。手动进下载模式：按住 BOOT 再开机。小钛只写应用槽 `main_app`（`ota_0`，0x210000），出厂系统占用的前 2 MB 不动；写完用看门狗复位回到应用。烧录命令由工具核对后给出，只写应用槽：

```sh
python3 -m esptool --chip esp32s31 -p <串口> --before no-reset --after no-reset --no-stub read-flash 0x8000 0xc00 board_pt.bin
python3 tools/firmware/app_only_flash.py <构建目录> --project firmware/esp-idf/esp32s31/mosaico-s31-xiaotai --port <串口> \
    --board-partition-table board_pt.bin
# 打印：python -m esptool --chip esp32s31 -p <串口> ... --after watchdog-reset --no-stub write-flash 0x210000 <构建目录>/mosaico_s31_xiaotai.bin
```

不要整片擦除，也不要用 `idf.py flash` 或 `write-flash @flash_args`：前者抹掉出厂系统，后两者会改写出厂的引导程序、分区表和 otadata。

### 首次全量烧录与保留 `nvs` 的开发烧录

| | 首次全量烧录 | 开发烧录（只写应用槽，保留 `nvs`） |
|---|---|---|
| 什么时候用 | 新板第一次装小钛（这块板的全量烧录还会抹掉出厂系统，基础版不需要）、要换分区表或引导程序、板上数据要从头来 | 日常改了代码再试 |
| 怎么烧 | 整片擦除后写引导程序、分区表和应用（`idf.py flash`、`write-flash @flash_args`） | `app_only_flash.py` 核对后只写应用槽 |
| `nvs`（设置、Wi-Fi、绑定） | 清空 | 一个字节不动 |
| 设备指纹 | 不变：3.0 指纹只由芯片的站点 MAC 和产品配置的大小写得出（`xiaotai_identity_mac_fingerprint()`），不读存储，同一颗芯片擦除前后一样，平台仍认得这台设备 | 不变 |
| 烧完要做什么 | 绑定（设备号、密钥）随 `nvs` 一起没了：重新配网，用新的验证码重新绑定 | 什么都不用做，不用新验证码 |

例外只有一种：早期固件按 12 位大写紧凑 MAC（不带冒号）绑定的设备，它的指纹靠 `nvs` 里存的同样文本的客户端号维持。全量擦除后存储里没了这串字，指纹变回 3.0 的冒号形式，平台不再按旧文本认它，只能重新绑定。这类设备开发时只用开发烧录。开机日志的 `fingerprint:` 行只报是哪种形式、几个字符，不打印指纹本身。

实板上的做法（2026-12-16 实测）：先让芯片进下载模式，再连 ROM 的下载口烧写，命令里的 `--before default-reset` 换成 `--before no-reset`。原因是从下载口发 `default-reset` 会让板子重启回出厂系统，USB 设备随之换了一个，esptool 跟不上，连接中途报错（这一步不会写入任何数据）。进下载模式有两种办法：按住 BOOT 再开机；或者在出厂系统运行时，从它的 USB 串口发出 USB 转串口芯片式的“进下载”线路状态（RTS 抬起、DTR 拉低，再在 DTR 为高时放下 RTS）。下载口会以同一个 USB 序列号重新出现，串口名可能变化，要按序列号找。

## 首次使用

开机后屏幕亮起，按 Function 键或点屏幕开始；配网与 AI 对话的步骤随第一次实板验证补全。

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

只支持 ESP-IDF 6.1（只有 6.1 认识 `esp32s31`）。端口的 ESP-IDF 实现必须带上 `cache_arbiter.c`。TiRTC SDK 只从官网发布页取包并核对哈希，不进仓库。

## 原理图与硬件资料

硬件事实见 [`boards/espressif/esp-mosaico-v3/board.json`](../../../boards/espressif/esp-mosaico-v3/board.json) 与板级说明；原理图以乐鑫官方发布的 ESP-Mosaico 资料为准。

## 开发

产品选择在 [`products/mosaico-s31-basic/product.json`](../../../products/mosaico-s31-basic/product.json)；工程在 `firmware/esp-idf/esp32s31/mosaico-s31-xiaotai/`，现在是骨架（分区表与板级配置已定）。

## 编译

```sh
idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai -B <构建目录> --preview set-target esp32s31
idf.py -C firmware/esp-idf/esp32s31/mosaico-s31-xiaotai -B <构建目录> build
```

需要 ESP-IDF 6.1（`esp32s31` 是预览目标）。当前是基础版：3.0 的 port、framework、hal 与桌面样例接入，开机打印板子身份、能力核对、20 步自测结果（由 JSON 协议帧驱动）和 11 步信令自测结果（进程内信令桥与联系人）；屏、触摸、音频驱动还没接入，TiRTC 有默认关闭的可选构建（只编译验证过）。

## 测试

```sh
python3 tools/check_3_0_boundaries.py
python3 tools/build.py --validate
python3 tools/run_3_0_host_tests.py
```

## 排查

- 烧录后进不了小钛：确认只写了 `main_app`，并用了 `--after watchdog-reset`。
- 烧完后电脑上看不到这块板的 USB 设备：基础版没有 USB 控制台，开机日志只从 UART0（模块右侧排针 GPIO58/59，115200）输出，要接 USB 转串口才能看到。回到下载模式：按住 BOOT 再开机。
- `set-target esp32s31` 报不认识目标：ESP-IDF 版本不是 6.1。

## 验证状态与已知限制

- 板卡清单 `status` 为 `bring-up`：不进下载页和发布资产。
- 实板（2026-12-16，核心板 V1.2，第一次烧写）：
  - 芯片：esptool 认出 ESP32-S31（revision v0.0），USB 模式 USB-OTG。
  - 板上分区表（只读 0x8000）：`main_app` 是 `ota_0 @ 0x210000`，与本工程一致。出厂布局比本工程的 `partitions.csv` 新一版：`main_app` 大小 0x770000（工程里写 0xdf0000），其后是 `assets`（spiffs，0x980000，0x680000）。基础版应用 0x3ba00 字节，远小于两者；应用将来超过 0x770000 会写进 `assets`，`app_only_flash.py --board-partition-table` 先读回板上的表核对：目标槽偏移、容量、会不会写进相邻的 `assets`，魔数和 MD5 坏了也拒绝，拒绝时写明差多少字节（例如镜像 0x936677 对槽 0x770000：超 0x1c6677 字节）。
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
- TiRTC：默认构建不含；可选构建见上两条。
- 拼接模块（摄像头等）暂不使用。
