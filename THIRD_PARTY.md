# 第三方资产清单

[中文](THIRD_PARTY.md) · [English](THIRD_PARTY.en.md)

引入流程、许可准入和来源记录格式见 [授权与代码来源](docs/licensing.md)。

本文件记录随仓库和固件分发的二进制来源。根目录 MIT License 覆盖项目自有源码和文档。

维护者确认 TiRTC SDK、唤醒模型 `nihaoxiaotai`、提示音和铃声为项目自有，允许再分发。下表各项都不构成公开发布阻塞。

| 资产 | 分发 | 许可证（SPDX 标识） | 来源 |
| --- | --- | --- | --- |
| `platforms/**/third_party/tirtc/` 和 `firmware/**/components/tirtc_sdk/` 内的 TiRTC 静态库及头文件 | 自有，允许再分发 | 待确认 | 各 SDK 包的 README/manifest；ESP32-S3、ESP32-P4 和 BK7258 包均为 2.6.3 |
| `platforms/esp-idf/components/starter_voice/vendor/` | 随仓库分发 | 待确认 | Voicute onnx-wakeword 的 ESP32 前处理/后处理子集，提交见下文 |
| `product/assets/models/nihaoxiaotai/` 及固件工程中的目标模型副本 | 自有，允许再分发 | 待确认 | 项目唤醒模型及配套 head 数据 |
| ESP32 共用 `ui_font_cn_16.c`、`ui_font_cn_24.c`、P4 `main/ui/font/lv_font_cn_14.c` 及 3.0 状态屏 `app/status_panel/src/status_panel_cjk16.c`（由 `ui_font_cn_16.c` 转成 16×16 单色 GB2312 字形，`tools/generate_status_panel_cjk.py`） | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK SC Regular 2.004，固定源码与哈希见[字体来源](product/assets/fonts/noto-sans-sc/README.md)。分发时保留该目录的 OFL 与版权声明 |
| BK7258 的 `platforms/beken/runtime/assets/xiaotai_ui_assets.c` 内生成字体 | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK 字体子集，见[生成说明](platforms/beken/runtime/assets/README.md)。分发时保留[许可原文与版权声明](platforms/beken/runtime/assets/OFL-1.1.txt) |
| `product/assets/audio/` 及固件工程中保留的提示音、铃声副本 | 自有，允许再分发 | 待确认 | 工程内嵌提示音和铃声 |
| ESP32-P4 工程中的预编译 H.264 库及配套组件 | 按组件许可证分发 | Apache-2.0 | 板卡工程携带的二进制和头文件，组件目录含 Apache-2.0 LICENSE |
| `product/third_party/lua/` | MIT | MIT | Lua 5.4.9 解释器和辅助 API。固定来源、SHA-256 和许可见 [Lua 随包说明](product/third_party/lua/README.md) |
| `product/third_party/micropython/` | MIT | MIT | MicroPython 1.29.0 Embed，固定来源、摘要及许可见 [MicroPython 随包说明](product/third_party/micropython/README.md)。 |
| IDF managed components | 遵循各组件许可证 | 待确认 | `dependencies.lock` 锁定的供应商组件。保留各组件 LICENSE 和 NOTICE |

Voicute 本地参考源码提交：`61e76c5a12ac33da0def7bceba2e07228ad03e63`。

## JL701N 开发测试包

[来源清单](net/rtc/sources.json) 的 `development` 单独登记 TiRTC Nano 2.7.0 mini 的发布方 CI 构建。
`commit` 是 TiRTC 源码提交，`sdk_commit` 是厂商 SDK 提交，`build` 是原包构建号。
下载地址和摘要须经代码所有者审核。摘要用于校验文件完整性，来源仍限发布方渠道。
仓库只登记来源，不随仓库分发此包。正式发布前须换用发布方正式包并重新验证。

用 `python3 tools/tirtc_sources.py url jl701n-nano-mini-ci` 查询地址，下载原包到仓库外。
用 `python3 tools/tirtc_sources.py verify jl701n-nano-mini-ci <原包路径>` 核对整包、库、头文件及构建信息。
`check` 仅检查清单和仓库中的二进制文件。ESP-IDF 选包和正式下载流程不会选中此测试包。
