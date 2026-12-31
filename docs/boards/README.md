# 已支持开发板

[中文](README.md) · [English](README.en.md)

先核对实物型号，再从[固件下载](../downloads.md)选择对应固件，按本板指南烧录。

接入新板或定制屏幕与按键时，请参阅[开发板能力声明与显示/交互对接指南](../framework/board-capability-and-display-guide.md)。

本页按 `boards/*/*/board.json` 维护。板卡编号是构建、固件包和日志中的永久身份。
选择板卡时还要核对完整型号和印刷电路板版本；同一芯片的固件也不一定能互换。

表中的 AEC 指声学回声消除。Flash 指闪存，PSRAM 指用于音视频缓冲的大块运行内存。

[固件下载](../downloads.md)集中维护当前发布版本；开发板指南说明适用硬件，再按“烧录工具 → 烧录步骤 → 首次使用”
说明用户操作；分文件烧录、源码编译和硬件参数随后说明。各板的 USB 接口、下载模式、
烧录地址和镜像数量以本板指南为准。

| 板卡 ID（仓库中的开发板唯一名称） | 厂商与型号 | 平台 | 资源 | 能力 | 实板记录 | 说明 |
|---|---|---|---|---|---|---|
| `lckfb-esp32s3` | 立创·实战派 ESP32-S3（ESP32-S3-WROOM-1-N16R8，PCB V1.0.1） | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC、音频、屏幕、触摸、摄像头、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#lckfb-esp32s3) · [开发板指南](lckfb-esp32s3/README.md) |
| `waveshare-esp32p4-touch-lcd-43c-v10` | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3（PCB V1.0） | ESP32-P4 / ESP-IDF 6.1.1 | 32 MB Flash / 32 MB PSRAM | AEC、音频、屏幕、触摸、摄像头、Hosted Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#waveshare-esp32p4-touch-lcd-43c-v10) · [开发板指南](waveshare-esp32p4-touch-lcd-43c-v10/README.md) |
| `lckfb-bk7258` | 立创·实战派 BK7258 | BK7258 / Beken AVDK | 8 MiB Flash / 16 MiB PSRAM / 640 KiB SRAM（构建配置） | 音频、屏幕、触摸、H.264 摄像头、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#lckfb-bk7258) · [开发板指南](lckfb-bk7258/README.md) |
| `m5stack-cores3-lite` | M5Stack CoreS3-Lite（K128-Lite / ILI9342C 屏幕） | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC、音频、触摸屏、GC0308、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#m5stack-cores3-lite) · [开发板指南](m5stack-cores3-lite/README.md) |
| `mgkfb-bk7258` | 觅感 AI 玩具开发板 BK7258（PCB 版本待核对） | BK7258 / AVDK SMP | 8 MiB Flash（用户确认）/ 16 MiB PSRAM | 双屏眼睛、按键、音频、H.264 摄像头、Wi-Fi | 双屏眼睛已实板验证 | [下载固件与发布说明](../downloads.md#mgkfb-bk7258) · [开发板指南](mgkfb-bk7258/README.md) |
| `espressif-esp-mosaico-v3` | 乐鑫 ESP-Mosaico（ESP32-S31，480×480 AMOLED，核心板 V1.2） | ESP32-S31 / ESP-IDF 6.1 | 16 MB Flash / 16 MB PSRAM | AEC、音频、屏幕、触摸、Wi-Fi | 未实板验证（3.0 基础版样例） | 未发布 · [开发板指南](espressif-esp-mosaico-v3/README.md) |
| `lckfb-szpi-esp32s31` | 立创·实战派 ESP32-S31 先锋版（V1.3，320×240 屏） | ESP32-S31 / ESP-IDF 6.1 | 16 MB Flash / 16 MB PSRAM | 屏幕、触摸、按键、音频（ES8389）、Wi-Fi；无摄像头、无硬件 AEC | 3.1 适配，仅编译验证，待实板验证 | 未发布 · [开发板指南](lckfb-szpi-esp32s31/README.md) |
| `luckfox-pico-ultra-w` | 幸狐 Luckfox Pico Ultra W（eMMC） | RV1106 / Buildroot Linux | eMMC 约 7.28 GiB / DDR 待核对 | 16 kHz 音频、720×720 触摸屏、MIS5001 摄像头、H.264、Wi-Fi | 3.0 适配中，待整机验收 | [官方系统底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [从源码编译](luckfox-pico-ultra-w/README.md#从源码生成安装包) · [烧录与安装](../../boards/luckfox/pico-ultra-w/flash.md) · [开发板说明](luckfox-pico-ultra-w/README.md) |
| `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | 微雪 ESP32-P4-WIFI6-Touch-LCD-3.5（芯片 rev3，480×320 屏） | ESP32-P4 / ESP-IDF 6.1 | 16 MB Flash / 32 MB PSRAM | AEC、音频、屏幕、触摸、H.264 摄像头、Wi-Fi（C6 协处理器） | 3.0 基础版的启动、联网、登录和绑定保留已实板验证；屏幕画面、触摸、声音和摄像头待实板验证 | 未发布 · [开发板指南](waveshare-esp32-p4-wifi6-touch-lcd-3-5/README.md) |
| `lckfb-szpi-esp32s3` | 立创·实战派 ESP32-S3（PCB V1.0.1，320×240 屏） | ESP32-S3 / ESP-IDF 6.1 | 16 MB Flash / 8 MB PSRAM | 屏幕、触摸、按键、Wi-Fi、音频（ES7210 + ES8311）、摄像头（DVP MJPEG） | 3.0 基础版的启动、联网、登录、绑定保留和换双槽分区已实板验证；屏幕画面、触摸、声音、摄像头和通话只在早期固件上验证过（[#176](https://github.com/tangeai/xiaotai/issues/176)），改为共享工程后待实板验证 | 未发布 · [开发板指南](lckfb-szpi-esp32s3/README.md) |
| `xmini-c3-v3` | Xmini-C3 V3（128×64 单色 OLED） | ESP32-C3 / ESP-IDF 6.1 | 16 MB Flash / 无 PSRAM | 单色屏、按键、音频（ES8311）、Wi-Fi；T1，无摄像头、无触摸 | 未实板验证（3.0 基础版，只编译） | 未发布 · [开发板指南](xmini-c3-v3/README.md) |
| `waveshare-esp32-c6-touch-amoled-1-8-v2` | 微雪 ESP32-C6-Touch-AMOLED-1.8（硬件 V2，368×448 竖屏） | ESP32-C6 / ESP-IDF 6.1.1 | 16 MB Flash / 无 PSRAM | 屏幕、触摸、按键、音频（ES8311）、Wi-Fi；T1，无摄像头 | 未实板验证（3.0 基础版，只编译） | 未发布 · [开发板指南](waveshare-esp32-c6-touch-amoled-1-8-v2/README.md) |
| `ace86s-baseboard-v3` | 百里 ACE86S Module + Baseboard V3 | JL701N（BR28）/ 百里 AI Audio UI SDK | Flash、PSRAM 容量待核实 | 单麦、DAC 内部回声参考、PB1 单键、BK7238 模组，无屏、无相机 | 3.0 待实板验证 | 仅诊断工程 · [开发板指南](ace86s-baseboard-v3/README.md) |

## 板卡 ID 更名对照

目录名和板卡 ID 按厂商官方型号书写。同一型号的硬件版次引脚不兼容时，名字里保留版次；其余版次只记在 `board.json` 的 `revision`。查旧文档、旧日志或旧编译目录时按下表换算。

| 官方型号 | 旧 ID | 新 ID | 旧目录 | 新目录 |
|---|---|---|---|---|
| ESP32-P4-WIFI6-Touch-LCD-3.5 | `waveshare-p4-rev3-v3` | `waveshare-esp32-p4-wifi6-touch-lcd-3-5` | `boards/waveshare/p4-rev3-v3` | `boards/waveshare/esp32-p4-wifi6-touch-lcd-3-5` |
| 立创·实战派 ESP32-S3 | `lckfb-szpi-esp32s3-v3` | `lckfb-szpi-esp32s3` | `boards/lckfb/szpi-esp32s3-v3` | `boards/lckfb/szpi-esp32s3` |
| Xmini-C3 V3 | `xmini-c3-v3-v3` | `xmini-c3-v3` | `boards/xmini/c3-v3-v3` | `boards/xmini/c3-v3` |

固件下载、功能范围和已知问题见各板发布说明；烧录、配网和开发步骤见对应开发板指南。
“已实板验证”仅指已有记录中的固件与测试范围，不表示任意源码构建均已验收。

新增板卡时同步更新 manifest（板卡清单）、板级短 README 和本目录下的完整使用文档。
板卡照片须与实际硬件版本一致，不能用其他版本或尺寸的照片代替。

TODO：逐板补齐与固件 SHA-256 校验值绑定的验证日期、串口日志摘要、功能矩阵、
印刷电路板版本、芯片版本和 Hardware IR（硬件信息记录）。
该事项只补充证据，不改变现有板卡已跑通的结论。

所有板卡使用页遵守[参与开发中的文档要求](../../CONTRIBUTING.md#文档要求)。每块板的
页面都包含硬件、工具链、开发、编译、烧录、测试和排查说明。
