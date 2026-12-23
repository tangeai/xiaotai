# ACE86S 构建二进制清单

## TiRTC

本分支使用 TiRTC Nano 2.7.0 的云端 Release 构建包（mini，`26243aa__20261223-161313`）。
包名、整包摘要、tirtc-nano 提交和原厂 SDK 基线见
[来源清单](tirtc.release.pin)，工具链与能力见[原包构建信息](manifest/build-info.env)。

| 文件 | SHA-256 |
|---|---|
| `platforms/byle/third_party/tirtc/lib/libTiRTC.a` | `350258006ed0912d2e0fa9698cd0175cf8a76f756561d2619f95e6ae5c4843ed` |

百里固件使用原包中的 `basedef.h`、`tiRTC.h` 和 `tirtc_jl701n.h`。构建入口逐个核对头文件、
库摘要和符号。TiRTC 基于纯净百里 SDK 编译。整机使用下列补丁，直接链接上述库。
本包只支持 TGTRP 对端，未开启 SSL、DTLS 或 SCTP。平台加密实现由百里 SDK 提供。

## 小钛唤醒语法

[`wake_section.bin`](../platforms/byle/kws/xiaotai-wake/wake_section.bin) 来自小钛 ByleStudio 工程的
Unisound KWS 语法，大小为 504 字节，SHA-256 为
`302241fad2279392292ae542b808eb030d608e6fcced6af355c7e9b25a0d87e1`。
[构建时](README.md#默认唤醒词小钛小钛)复用官方 SDK 的声学模型与命令段。本项目的语法分发范围和设备授权要求见[第三方资产清单](../THIRD_PARTY.md)。

## 百里 SDK 与工具链

开发者自行获取 [固定提交的厂商 SDK](byle-sdk.pin) 和百里 pi32v2 工具链，按
[补丁说明](README.md) 应用 9 个补丁。预构建从 SDK 自带资源准备
`byle_kws_api.a`、`lib_ansA.a`、`lib_kwsA.a`。应用侧复用的
`lwip_service138.a` 在构建目录中从开发者的官方库生成并校验，详情见
[生成脚本](tools/build_byle_lwip.py)。

分发单库或包含它的固件时，请附上[组件版权和许可声明](TIRTC-NOTICES.md)。
升级步骤见[更换 TiRTC 预编译包](TIRTC-UPGRADE.md)。
