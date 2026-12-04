# 已支持开发板

[中文](README.md) · [English](README.en.md)

先核对实物型号，再从[固件下载](../downloads.md)选择对应固件，按本板指南烧录。

本页按 `boards/*/*/board.json` 维护。板卡编号是构建、固件包和日志中的永久身份。
选择板卡时还要核对完整型号和印刷电路板版本；同一芯片的固件也不一定能互换。

表中的 AEC 指声学回声消除。Flash 指闪存，PSRAM 指用于音视频缓冲的大块运行内存。

[固件下载](../downloads.md)集中维护当前发布版本；开发板指南说明适用硬件，再按“烧录工具 → 烧录步骤 → 首次使用”
说明用户操作；分文件烧录、源码编译和硬件参数随后说明。各板的 USB 接口、下载模式、
烧录地址和镜像数量以本板指南为准。

| 板卡 ID（仓库中的开发板唯一名称） | 厂商与型号 | 平台 | 资源 | 能力 | 实板记录 | 说明 |
|---|---|---|---|---|---|---|
| `lckfb-esp32s3` | 立创·实战派 ESP32-S3（ESP32-S3-WROOM-1-N16R8，PCB V1.0.1） | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC、音频、屏幕、触摸、摄像头、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#lckfb-esp32s3) · [开发板指南](lckfb-esp32s3/README.md) |
| `waveshare-esp32p4-touch-lcd-43c-v10` | Waveshare ESP32-P4-WIFI6-Touch-LCD-4.3 | ESP32-P4 / ESP-IDF 6.1.1 | 32 MB Flash / 32 MB PSRAM | AEC、音频、屏幕、触摸、摄像头、Hosted Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#waveshare-esp32p4-touch-lcd-43c-v10) · [开发板指南](waveshare-esp32p4-touch-lcd-43c-v10/README.md) |
| `lckfb-bk7258` | 立创·实战派 BK7258 | BK7258 / Beken AVDK | 8 MiB Flash / 16 MiB PSRAM / 640 KiB SRAM（构建配置） | 音频、屏幕、触摸、H.264 摄像头、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#lckfb-bk7258) · [开发板指南](lckfb-bk7258/README.md) |
| `m5stack-cores3-lite` | M5Stack CoreS3-Lite (K128-Lite) | ESP32-S3 / ESP-IDF 6.1.1 | 16 MB Flash / 8 MB PSRAM | AEC、音频、触摸屏、GC0308、Wi-Fi | 已实板验证 | [下载固件与发布说明](../downloads.md#m5stack-cores3-lite) · [开发板指南](m5stack-cores3-lite/README.md) |
| `mgkfb-bk7258` | 觅感 AI 玩具开发板 BK7258（PCB 版本待核对） | BK7258 / AVDK SMP | 8 MiB Flash（用户确认）/ PSRAM 待测 | 双屏眼睛、按键、音频、H.264 摄像头、Wi-Fi | 双屏眼睛已实板验证 | [下载固件与发布说明](../downloads.md#mgkfb-bk7258) · [开发板指南](mgkfb-bk7258/README.md) |

固件下载、功能范围和已知问题见各板发布说明；烧录、配网和开发步骤见对应开发板指南。
“已实板验证”仅指已有记录中的固件与测试范围，不表示任意源码构建均已验收。

<a id="xiaotai-esp32-boards"></a>

## 小钛 ESP32 仓库支持的开发板

下面三块板的固件和源码在[小钛 ESP32 仓库](https://github.com/tangeai/xiaotai-esp32)（`tangeai/xiaotai-esp32`），
不在本仓库的板卡清单里。固件从那里的 [Release](https://github.com/tangeai/xiaotai-esp32/releases/latest) 下载：按文件名里的固件关键字选完整镜像
（以 `_merged.bin` 结尾，从 `0x0` 写入，会覆盖已保存的 Wi-Fi 和绑定信息）。烧录、配网、功能和编译见各板页面（中文）。

| 厂商与型号 | 芯片 | 屏幕与摄像头 | 主要功能 | 固件关键字 | 开发板页面 |
|---|---|---|---|---|---|
| GUITION JC1060F570C（模组 ESP32-S31-WROOM-3-N16R16V） | ESP32-S31 | 7 寸 1024×600 触摸屏，无摄像头 | AI 对话、设备对讲、微信语音通话、多人对讲、实时查看（声音）、门禁 | `guition-esp32s31` | [GUITION JC1060F570C](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/GUITION-JC1060F570C.md) |
| 启明云端 WT99P461-S1（硬件版本 1V1） | ESP32-P4，Wi-Fi 由 ESP32-C61 提供 | 1024×600 触摸屏，有摄像头 | 门禁、AI 对话、AI 看图、设备对讲、微信语音和视频通话、多人对讲、实时查看 | `qiming-esp32p4` | [WT99P461-S1](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/WT99P461-S1.md) |
| Xmini C3（硬件版本 V3） | ESP32-C3 | 128×64 单色屏，一个按键，无摄像头 | AI 对话、设备对讲、微信语音通话、多人对讲、实时查看（声音）、门铃室外机 | `xmini-esp32c3` | [Xmini C3](https://github.com/tangeai/xiaotai-esp32/blob/main/docs/开发板/Xmini-C3.md) |

新增板卡时同步更新 manifest（板卡清单）、板级短 README 和本目录下的完整使用文档。
板卡照片须与实际硬件版本一致，不能用其他版本或尺寸的照片代替。

TODO：逐板补齐与固件 SHA-256 校验值绑定的验证日期、串口日志摘要、功能矩阵、
印刷电路板版本、芯片版本和 Hardware IR（硬件信息记录）。
该事项只补充证据，不改变现有板卡已跑通的结论。

所有板卡使用页遵守[参与开发中的文档要求](../../CONTRIBUTING.md#文档要求)。每块板的
页面都包含硬件、工具链、开发、编译、烧录、测试和排查说明。
