# 第三方资产清单

[中文](THIRD_PARTY.md) · [English](THIRD_PARTY.en.md)

引入流程、许可准入和来源记录格式见 [授权与代码来源](docs/licensing.md)。

向 `3.0`、`3.1` 或 `2.1` 提交 PR 时，[许可检查](.github/workflows/license-checks.yml)会根据目标分支的基准提交核对第三方资产变更与本清单。

本文件记录随仓库和固件分发的二进制来源。根目录 MIT License 覆盖项目自有源码和文档。

维护者确认 TiRTC SDK、唤醒模型 `nihaoxiaotai`、提示音和铃声为项目自有，允许再分发。下表各项都不构成公开发布阻塞。

| 资产 | 分发 | 许可证（SPDX 标识） | 来源 |
| --- | --- | --- | --- |
| `hal/drivers/gc0308/settings.h` | 随仓库分发，保留[许可文本](hal/drivers/gc0308/LICENSE-Apache-2.0.txt)与版权声明 | Apache-2.0 | [Espressif esp_cam_sensor 2.6.0](https://components.espressif.com/components/espressif/esp_cam_sensor/versions/2.6.0)，展开 `sensors/gc0308/private_include/gc0308_settings.h` 的 QVGA 子采样表，选择 YUYV，分离复位；原头文件 SHA-256：`c074d8b9f052a73a95e18e78e0d12ec6e0b25ee75f333e06cb65a0bf2ff03225` |
| `platforms/**/third_party/tirtc/` 和 `firmware/**/components/tirtc_sdk/` 内的 TiRTC 静态库及头文件 | 自有，允许再分发 | 待确认 | 各 SDK 包的 README/manifest；ESP32-S3、ESP32-P4 和 BK7258 包均为 2.6.3 |
| `platforms/esp-idf/components/starter_voice/vendor/` | 随仓库分发 | 待确认 | Voicute onnx-wakeword 的 ESP32 前处理/后处理子集，提交见下文 |
| `product/assets/models/nihaoxiaotai/` 及固件工程中的目标模型副本 | 自有，允许再分发 | 待确认 | 项目唤醒模型及配套 head 数据 |
| ESP32 共用 `ui_font_cn_16.c`、`ui_font_cn_24.c`、P4 `main/ui/font/lv_font_cn_14.c` 及 3.0 状态屏 `app/status_panel/src/status_panel_cjk16.c`（由 `ui_font_cn_16.c` 转成 16×16 单色 GB2312 字形，`tools/generate_status_panel_cjk.py`） | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK SC Regular 2.004，固定源码与哈希见[字体来源](product/assets/fonts/noto-sans-sc/README.md)。分发时保留该目录的 OFL 与版权声明 |
| `product/assets/audio/` 及固件工程中保留的提示音、铃声副本 | 自有，允许再分发 | 待确认 | 工程内嵌提示音和铃声 |
| ESP32-P4 工程中的预编译 H.264 库及配套组件 | 按组件许可证分发 | Apache-2.0 | 板卡工程携带的二进制和头文件，组件目录含 Apache-2.0 LICENSE |
| `product/third_party/lua/` | MIT | MIT | Lua 5.4.9 解释器和辅助 API。固定来源、SHA-256 和许可见 [Lua 随包说明](product/third_party/lua/README.md) |
| `product/third_party/micropython/` | MIT | MIT | MicroPython 1.29.0 Embed，固定来源、摘要及许可见 [MicroPython 随包说明](product/third_party/micropython/README.md)。 |
| 3.0 通用界面层与主机测试所用 LVGL v9.5.0 | 构建与主机测试外部拉取（不随仓库分发源码） | MIT | [lvgl/lvgl](https://github.com/lvgl/lvgl) 标签 `v9.5.0`（提交 `85aa60d18b3d5e5588d7b247abf90198f07c8a63`）。与 2.x 遗留工程及字体回归测试锁定的 LVGL 8.3.11（`74d0a816a440eea53e030c4f1af842a94f7ce3d3`）隔离使用 |
| 3.0 通用彩屏界面中文字库（Noto Sans SC Medium 500 派生字形） | SIL OFL 1.1 | OFL-1.1 | [google/fonts](https://raw.githubusercontent.com/google/fonts/2894aab31764f10f29c421bdfd2340d3b382d384/ofl/notosanssc/NotoSansSC%5Bwght%5D.ttf)（提交 `2894aab31764f10f29c421bdfd2340d3b382d384`，与 `tangeai/xiaotai-esp32@v0.5.5` 随附 `NotoSansSC[wght].ttf` 字节一致，SHA-256 `a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da`；版权归 Adobe 2014–2021，保留字族名 `Source`）。3.0 仅收录纯 OFL-1.1 字形，不含任何来源不明的旧位图；分发时保留 OFL-1.1 许可与版权声明 |
| 3.0 单色界面 5×7 点阵字模（Lierda 5×7） | 随仓库分发 | Apache-2.0 | 源自 [`tangeai/xiaotai-lierda`](https://github.com/tangeai/xiaotai-lierda/blob/366dec0ef2da3dc1061a1e77bbccf741f0aa6c6e/examples/NT26FxDx_OpenKit/tirtc_lite/src/ui/ssd1306_display.c) 提交 `366dec0ef2da3dc1061a1e77bbccf741f0aa6c6e`（基于利尔达 SSD1306 示例），经 `tangeai/xiaotai-esp32@v0.5.5`（`781dcd4a176f4f5ea9b53eeb391b3133e85fd581`）`sdk/themes/xiaotai_theme_mono128/src/mono_glyph5.c` 引入，字模表与像素渲染代码分离；保留 Lierda Science & Technology Group Co., Ltd.（2023）与 Shenzhen Tange Intelligent Technology Co., Ltd.（2026）版权及 Apache-2.0 许可声明 |
| `hal/drivers/gc9a01/init.h` 圆屏初始化表 | 随仓库分发 | Apache-2.0 | 源自 Espressif [`esp_lcd_gc9a01.c`](https://github.com/espressif/esp-bsp/blob/901d9481034e2095a2faf8a72f4ecf05680ddd71/components/lcd/esp_lcd_gc9a01/esp_lcd_gc9a01.c) 提交 `901d9481034e2095a2faf8a72f4ecf05680ddd71`（原文件 SHA-256 `4cb0dcf98f7b5a8932d0b406db4b4caa6399efecb98747b0b4a313a5da19f82e`）。将 `vendor_specific_init_default[]` 改为内联参数并省略零延时，保留上游版权与许可声明 |
| IDF managed components | 遵循各组件许可证 | 待确认 | `dependencies.lock` 锁定的供应商组件。保留各组件 LICENSE 和 NOTICE |

Voicute 本地参考源码提交：`61e76c5a12ac33da0def7bceba2e07228ad03e63`。

## 微信通话授权引导音

`product/assets/audio/prompts/wechat_auth_guide_8k.wav` · “请先在小程序授权微信通话”

SHA-256 `d85a32270ac9a813f43f5be92b24887f7ddc63ccea21f3f4b9597ad16c9f4195`

仓库仅分发合成的 WAV，不包含模型、音色权重或合成工具。

- [Kokoro](https://github.com/hexgrad/kokoro) (`Apache-2.0`), [Kokoro-82M-v1.1-zh](https://huggingface.co/hexgrad/Kokoro-82M-v1.1-zh/tree/01e7505bd6a7a2ac4975463114c3a7650a9f7218) · [ONNX 6cc0f0d](https://huggingface.co/onnx-community/Kokoro-82M-v1.1-zh-ONNX/tree/6cc0f0d2ebe369a68b0df87c2b65c1af8c0ac3e3). 原始权重和 ONNX 导出权重（含中文女声音色 `voices/zf_001.bin`）均采用 `Apache-2.0`。
- [ONNX Runtime 1.32.0](https://github.com/microsoft/onnxruntime/tree/v1.32.0) (`MIT`, CPU). 离线合成速度 1.35。用 SciPy 1.18.1 `resample_poly(1, 3)` 从 24 kHz 降至 8 kHz，经四阶 65 Hz 巴特沃斯零相位高通滤波后保留样本 `[1686:18387]`，两端各做 160 点线性淡入淡出，RMS 调至 3594 后四舍五入为单声道 PCM16 LE。

## AP 配网引导音

`product/assets/audio/prompts/ap_provisioning_guide_8k.wav` · “已进入配网模式，请连接小钛热点”

8 kHz 单声道有符号 PCM16 LE WAV，44 字节文件头，18,480 个采样点，2.31 秒，37,004 字节。

SHA-256 `889c451000f3a3fc02799ad34448ff6aacc4a976e0a458f5085c7b818de82342`

仓库仅分发合成的 WAV，不包含模型、音色权重或合成工具。

- [Kokoro](https://github.com/hexgrad/kokoro) (`Apache-2.0`), [Kokoro-82M-v1.1-zh](https://huggingface.co/hexgrad/Kokoro-82M-v1.1-zh/tree/01e7505bd6a7a2ac4975463114c3a7650a9f7218) · [ONNX 6cc0f0d](https://huggingface.co/onnx-community/Kokoro-82M-v1.1-zh-ONNX/tree/6cc0f0d2ebe369a68b0df87c2b65c1af8c0ac3e3). 原始权重和 ONNX 导出权重（含中文女声音色 `voices/zf_001.bin`）均采用 `Apache-2.0`。
- [ONNX Runtime 1.32.0](https://github.com/microsoft/onnxruntime/tree/v1.32.0)（`MIT`，CPU 单线程）。离线合成速度 1.35。用 SciPy 1.18.1 `resample_poly(1, 3)` 从 24 kHz 降至 8 kHz，经四阶 65 Hz 巴特沃斯零相位高通滤波后保留样本 `[1680:20160]`，两端各做 160 点线性淡入淡出，RMS 调至 3594 后四舍五入为单声道 PCM16 LE。

## 可选的本地唤醒词处理

[Voicute 前后处理](https://github.com/voicute/onnx-wakeword/tree/8002ba9a14d80c0f71447920d3f1c8ee986b1432/esp32/idf/voicute)使用 [MIT](core/media/sense/third_party/voicute-kws/LICENSE) 许可。参考提交 `8002ba9a14d80c0f71447920d3f1c8ee986b1432` 中 `mel_filterbank.h` 的原件 SHA-256 为 `6c4c0fb990de06dfa61c99c3050e0a11b30ce077e2619789c1d465abe6137c15`。复用仓内数值相同的滤波系数，见[逐文件来源和校验值](core/media/sense/third_party/voicute-kws/provenance.json)。此记录仅覆盖唤醒词处理用到的文件，保留上方 ESP32 子集的原有登记。

[模型与分类头](core/media/sense/third_party/voicute-kws/wake_profiles.json)单独配对核验。Voice R2 使用仓内自有资产。外部模型由使用者另行取得授权，仓库仅记录摘要。下列[可选推理依赖](core/media/sense/third_party/voicute-kws/kws-runtime-sources.txt)从各自的 Git 仓库构建，保留原许可。清单摘要按固定提交执行 `git ls-tree -r -z HEAD | sha256sum` 计算。

| 来源与提交 | 许可 | Git 文件清单 SHA-256 |
| --- | --- | --- |
| [TensorFlow Lite Micro](https://github.com/tensorflow/tflite-micro/tree/964e43d7ee3e82fe6abb6075b7f50506eafce79b) `964e43d7ee3e82fe6abb6075b7f50506eafce79b` | [Apache-2.0](https://github.com/tensorflow/tflite-micro/blob/964e43d7ee3e82fe6abb6075b7f50506eafce79b/LICENSE) | `6817e26464f5db03523f08f17e367d321414a7418f4a4261f0123bb7b8f737a7` |
| [FlatBuffers](https://github.com/google/flatbuffers/tree/187240970746d00bbd26b0f5873ed54d2477f9f3) `187240970746d00bbd26b0f5873ed54d2477f9f3` | [Apache-2.0](https://github.com/google/flatbuffers/blob/187240970746d00bbd26b0f5873ed54d2477f9f3/LICENSE) | `a5146f2d0c182f66eaa49e25ea127a60f835cfb2cb6195924cfeb3d6eeca777b` |
| [KissFFT](https://github.com/mborgerding/kissfft/tree/7bce4153c6bc8aba2db0e889e576f9d00505cbe1) `7bce4153c6bc8aba2db0e889e576f9d00505cbe1` | [BSD-3-Clause](https://github.com/mborgerding/kissfft/blob/7bce4153c6bc8aba2db0e889e576f9d00505cbe1/LICENSES/BSD-3-Clause) | `37633006b38debe37ef03925c079ae24956cef3a2c06d6f5ff428679b957d7d6` |
| [printf](https://github.com/eyalroz/printf/tree/f8ed5a9bd9fa8384430973465e94aa14c925872d) `f8ed5a9bd9fa8384430973465e94aa14c925872d` | [MIT](https://github.com/eyalroz/printf/blob/f8ed5a9bd9fa8384430973465e94aa14c925872d/LICENSE) | `4ca4f5d72eb7a0ff591ae09f72d9f2e34c22485935ff464d25022c6bd3991c6d` |

[78/xiaozhi-wake](https://github.com/78/xiaozhi-wake/tree/1f78092c90296c6e5c38625522ee0d9111d89275) 的 C99 推理引擎使用 [MIT](core/media/sense/third_party/xiaozhi-wake/LICENSE) 许可。提交 `1f78092c90296c6e5c38625522ee0d9111d89275` 的[逐文件来源和校验值](core/media/sense/third_party/xiaozhi-wake/provenance.json)覆盖源码、头文件和许可原文。

[预训练权重清单](core/media/sense/third_party/xiaozhi-wake/models_manifest.json)仅记录外部下载地址和校验信息，仓库不分发 `.xzwk` 文件。[上游列出的训练语料](https://github.com/78/xiaozhi-wake/blob/1f78092c90296c6e5c38625522ee0d9111d89275/README.md)包括 LibriSpeech（CC BY 4.0）、AISHELL-1/3（Apache-2.0）、AliMeeting（CC BY-SA 4.0）和 Synthetic RIR（MIT），无非商业限制（NC）语料。闭源商业产品如需避开 CC BY-SA 4.0，可用上游 [training/](https://github.com/78/xiaozhi-wake/tree/1f78092c90296c6e5c38625522ee0d9111d89275/training) 和自行选定的语料训练替换权重。

## JL701N 外部开发环境

百里 AI Audio UI SDK 与 ByleStudio 工具链由开发者按厂商许可自行取得。仓库只保存[固定版本与摘要](third_party/byle-sdk.pin)、验证工具和[环境步骤](port/byle/README.md)。
补丁重放使用 [Build 31](https://github.com/tangeai/xiaotai/tree/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party) 的九份模板，在本地临时副本中验证。仓库不分发厂商 SDK、工具链或打过补丁的源码。

## JL701N 开发测试包

[来源清单](net/rtc/sources.json) 的 `development` 单独登记 TiRTC Nano 2.7.0 mini 的发布方 CI 构建。
`commit` 是 TiRTC 源码提交，`sdk_commit` 是厂商 SDK 提交，`build` 是原包构建号。
下载地址和摘要须经代码所有者审核。摘要用于校验文件完整性，来源仍限发布方渠道。
仓库只登记来源，不随仓库分发此包。正式发布前须换用发布方正式包并重新验证。

用 `python3 tools/tirtc_sources.py url jl701n-nano-mini-ci` 查询地址，下载原包到仓库外。
用 `python3 tools/tirtc_sources.py verify jl701n-nano-mini-ci <原包路径>` 核对整包、库、头文件及构建信息。
`check` 仅检查清单和仓库中的二进制文件。ESP-IDF 选包和正式下载流程不会选中此测试包。

## BK7258 迁移登记包

[来源清单](net/rtc/sources.json) 的 `vendored` 单独登记 BK7258 的 TiRTC-Nano 2.6.3 mini（条目 `bk7258-avdk3.1.1.10-mini`，原包名 `tirtc__beken-bk7258__gcc-arm-none-eabi-10.3-2021.10__v2.6.3__mini`）。
该条目为 2.1 仓库内 `platforms/beken/third_party/tirtc` 的合规迁移登记；`net/rtc/` 下不存放任何二进制库文件。

- 目标芯片与 ABI：BK7258，ARM Cortex-M33（ARMv8-M Mainline），`eabi-hard-float`（`-mfpu=fpv5-sp-d16 -mfloat-abi=hard`），基于官方 `bk_avdk_smp` `release/v3.1.1.10`（`398cab28b938e69ba2071a597daf00845dd080b6`）与 `gcc-arm-none-eabi-10.3-2021.10`（GCC 10.3.1）构建。
- 校验摘要口径：清单固定了 `lib/libTiRTC.a`（SHA-256 `77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478`）、`manifest/build-info.env`、`README.md` 及 `include/tirtc/` 下全部 5 个头文件的真实 SHA-256。上游原包下载地址与外层归档摘要尚未取得，清单中显式记为 `null`，不伪造 URL，也不用静态库哈希冒充原包哈希。
- 能力与限制：mini 库不包含 `TiRtcEnableAudioJitterBuffer`（3.0 构建通过私有宏 `XIAOTAI_TIRTC_HAS_JITTER=0` 省略符号引用），不启用 HTTPS/DTLS/SCTP，链接依赖官方 AVDK 的 `psa_mbedtls`（Mbed TLS 3.5.2）。
- 许可与替换说明：维护者已确认 TiRTC SDK 为项目自有且允许再分发（上表 SPDX 标识仍记「待确认」）；取得发布方可追溯正式原包后应切换登记并重新核验原包摘要。

用 `python3 tools/tirtc_sources.py check` 在离线环境下核对清单规则、仓库二进制策略与 BK7258 迁移目录的全部文件 SHA-256 及 `build-info.env`。
用 `python3 tools/tirtc_sources.py locate bk7258-avdk3.1.1.10-mini --json` 或 `python3 tools/tirtc_sources.py verify bk7258-avdk3.1.1.10-mini platforms/beken/third_party/tirtc` 单独查询或核验该条目。ESP-IDF 选包与 `fetch` 下载流程不会选中此条目。

## 嵌入式 Linux 本地构建依赖

下表的 SHA-256 对应上游源码压缩包。解压前用 `sha256sum <文件名>` 核对。仓库只记录来源，源码包和编译产物保存在本地。

| 源码与版本 | 适用许可 | SHA-256 |
| --- | --- | --- |
| [Eclipse Mosquitto 2.0.18](https://mosquitto.org/files/source/mosquitto-2.0.18.tar.gz) | [EDL-1.0](https://github.com/eclipse-mosquitto/mosquitto/blob/v2.0.18/edl-v10) (BSD-3-Clause) | `d665fe7d0032881b1371a47f34169ee4edab67903b2cd2b4c083822823f4448a` |
| [Opus 1.3.1](https://downloads.xiph.org/releases/opus/opus-1.3.1.tar.gz) | [BSD-3-Clause](https://github.com/xiph/opus/blob/v1.3.1/COPYING) | `65b58e1e25b2a114157014736a3d9dfeaad8d41be1c8179866f144a2fb44ff9d` |
| [libjpeg-turbo 3.2.1](https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.1/libjpeg-turbo-3.2.1.tar.gz) | [IJG, BSD-3-Clause](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/3.2.1/LICENSE.md) | `c27ad72a68da151177929aa969ae773a2da5ac2af9ce946079314fdac8cece7f` |

- 仅构建 MQTT 客户端库 `libmosquitto`。在上游的[双许可](https://github.com/eclipse-mosquitto/mosquitto/blob/v2.0.18/LICENSE.txt)中仅选用 EDL-1.0（BSD-3-Clause），保留 `LICENSE.txt`、`edl-v10` 和版权声明。
- 音频编解码使用 `libopus`，保留 `COPYING`。
- JPEG 解码使用 `libjpeg` API，关闭 TurboJPEG API 和命令行工具。保留 `LICENSE.md`、`README.ijg` 及其中要求的 Independent JPEG Group 致谢。

  > This software is based in part on the work of the Independent JPEG Group.

## 系统动态库

嵌入式 Linux 的 HTTP 客户端复用目标系统的 `libcurl >= 7.85`。参考系统使用 OpenSSL 提供 TLS 支持，使用 cJSON 解析 JSON。交叉编译时使用与目标系统匹配的 SDK 头文件和动态库。HTTPS 默认使用板端系统 CA 信任库。仓库不分发这些库或 CA 证书集。

下表记录参考 SDK 的版本及对应上游源码包的 SHA-256，供核对来源。动态库文件的校验值由系统供应方提供。部署时使用供应方维护的兼容版本。

| 源码与版本 | 适用许可 | SHA-256 |
| --- | --- | --- |
| [libcurl 8.4.0](https://curl.se/download/curl-8.4.0.tar.xz) | [curl](https://github.com/curl/curl/blob/curl-8_4_0/COPYING) | `16c62a9c4af0f703d28bda6d7bbf37ba47055ad3414d70dec63e2e6336f2a82d` |
| [OpenSSL 1.1.1v](https://github.com/openssl/openssl/releases/download/OpenSSL_1_1_1v/openssl-1.1.1v.tar.gz) | [OpenSSL](https://github.com/openssl/openssl/blob/OpenSSL_1_1_1v/LICENSE) | `d6697e2871e77238460402e9362d47d18382b15ef9f246aba6c7bd780d38a6b0` |
| [cJSON 1.7.15](https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.15.tar.gz) | [MIT](https://github.com/DaveGamble/cJSON/blob/v1.7.15/LICENSE) | `5308fd4bd90cef7aa060558514de6a1a4a0819974a26e6ed13973c5f624c24b2` |

## 嵌入式 Linux 应用来源

| 项目 | 固定版本与来源 | 随附声明 |
| --- | --- | --- |
| 设备参考实现 | [tirtc-server-example 的 C 设备示例](https://github.com/tangeai/tirtc-server-example/tree/546c6d7e5045af1840859fc9bdf385166ab2fe53/thing-connect/device-sim/device-sim-c) | [MIT](port/linux/rv1106/third_party/device-core-MIT.txt) 和[上游声明](port/linux/rv1106/third_party/device-core-NOTICES.md) |
| 小钛大屏表情 | [界面源文件、版本与 SHA-256](app/companion_ui/large/third_party/xiaotai-face-source.json) | [界面与字体来源](app/companion_ui/large/third_party/ui-notices.md)，表情代码使用[界面目录的 MIT 许可](https://github.com/tangeai/xiaotai-lierda/blob/a860a2857d405b297843c77ec6acda5a6c9049c1/examples/NT26FxDx_OpenKit/tirtc_pro/ui/LICENSE) |
| 幸狐 Pico Ultra W 参考系统 | [幸狐 SDK](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1) | [构建配置与本地镜像校验值](port/linux/rv1106/third_party/firmware-baseline.json)，镜像和厂商库由开发者按原厂条款自行获取 |
| [GC2145 VGA RGB565 BE 寄存器表](hal/drivers/gc2145/gc2145.c) | [Espressif esp_cam_sensor @ `45aa0fd2b4dada59e2a4ab5660935a0d841c1955`](https://github.com/espressif/esp-video-components/blob/45aa0fd2b4dada59e2a4ab5660935a0d841c1955/esp_cam_sensor/sensors/gc2145/private_include/gc2145_dvp_8bit_20Minput_640x480_rgb565_be_15fps_windowing.h)；原文件 SHA-256: `0830587a030a551aa4a5a9a4c68eccfd3b65c4ce2f55a9f77d53c3d753bf1738` | Copyright 2025 Espressif Systems (Shanghai) CO LTD; `Apache-2.0` |
