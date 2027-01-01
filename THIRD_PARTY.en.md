# Third-party assets

[中文](THIRD_PARTY.md) · [English](THIRD_PARTY.en.md)

See [Licensing and provenance](docs/licensing.en.md) for intake rules, allowed licenses, and source-record requirements.

For pull requests targeting `3.0`, `3.1`, or `2.1`, [License checks](.github/workflows/license-checks.yml) uses the PR base commit to check third-party changes against the [Chinese inventory](THIRD_PARTY.md).

This file records binaries distributed with the repository and firmware. The root MIT License covers project-owned source and documentation.

The maintainer confirms that the TiRTC SDK, the `nihaoxiaotai` wake model, and the prompts and ringtones are project-owned and may be redistributed. None of the rows below block public release.

| Asset | Distribution | License (SPDX identifier) | Source |
| --- | --- | --- | --- |
| TiRTC static libraries and headers in `platforms/**/third_party/tirtc/` and `firmware/**/components/tirtc_sdk/` | Project-owned; redistribution allowed | 待确认 | Each SDK package README and manifest. ESP32-S3, ESP32-P4, and BK7258 packages are 2.6.3 |
| `platforms/esp-idf/components/starter_voice/vendor/` | Distributed with the repository | 待确认 | ESP32 preprocessing and postprocessing subset of Voicute onnx-wakeword. Commit below |
| `product/assets/models/nihaoxiaotai/` and target-model copies in firmware projects | Project-owned; redistribution allowed | 待确认 | Project wake model and associated head data |
| Shared ESP32 `ui_font_cn_16.c`, `ui_font_cn_24.c`, P4 `main/ui/font/lv_font_cn_14.c`, and the 3.0 status screen's `app/status_panel/src/status_panel_cjk16.c` (16x16 one-bit GB2312 glyphs converted from `ui_font_cn_16.c` by `tools/generate_status_panel_cjk.py`) | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK SC Regular 2.004. Pinned source and hash: [font provenance](product/assets/fonts/noto-sans-sc/README.en.md). Keep that directory's OFL and copyright notice with distributions |
| `product/assets/audio/` and retained prompt and ringtone copies in firmware projects | Project-owned; redistribution allowed | 待确认 | Prompts and ringtones embedded in the project |
| Precompiled H.264 libraries and associated components in the ESP32-P4 project | Distributed under the component license | Apache-2.0 | Binaries and headers carried by the board project. The component directory includes an Apache-2.0 LICENSE |
| `product/third_party/lua/` | MIT | MIT | Lua 5.4.9 interpreter and auxiliary API. See [vendored Lua notes](product/third_party/lua/README.md) for the hash and license. |
| `product/third_party/micropython/` | MIT | MIT | MicroPython 1.29.0 Embed, with the pinned source, checksum and license in the [vendor notes](product/third_party/micropython/README.md). |
| LVGL v9.5.0 used by the 3.0 common UI layer and host tests | Fetched externally for builds and host tests (source not vendored in this repository) | MIT | [lvgl/lvgl](https://github.com/lvgl/lvgl) tag `v9.5.0` (commit `85aa60d18b3d5e5588d7b247abf90198f07c8a63`). Isolated from the legacy 2.x firmware projects and font-lookup regression tests pinned to LVGL 8.3.11 (`74d0a816a440eea53e030c4f1af842a94f7ce3d3`) |
| 3.0 common color-display Chinese fonts (derived from Noto Sans SC Medium 500) | SIL OFL 1.1 | OFL-1.1 | [google/fonts](https://raw.githubusercontent.com/google/fonts/2894aab31764f10f29c421bdfd2340d3b382d384/ofl/notosanssc/NotoSansSC%5Bwght%5D.ttf) (commit `2894aab31764f10f29c421bdfd2340d3b382d384`, byte-identical to `NotoSansSC[wght].ttf` in `tangeai/xiaotai-esp32@v0.5.5`, SHA-256 `a3041811a78c361b1de50f953c805e0244951c21c5bd412f7232ef0d899af0da`; Copyright 2014-2021 Adobe, Reserved Font Name `Source`). 3.0 includes pure OFL-1.1 glyphs only and excludes all unverified legacy bitmaps; retain the OFL-1.1 license and copyright notice with distributions |
| 3.0 monochrome UI 5×7 dot-matrix glyph table (Lierda 5×7) | Distributed with the repository | Apache-2.0 | Derived from [`tangeai/xiaotai-lierda`](https://github.com/tangeai/xiaotai-lierda/blob/366dec0ef2da3dc1061a1e77bbccf741f0aa6c6e/examples/NT26FxDx_OpenKit/tirtc_lite/src/ui/ssd1306_display.c) commit `366dec0ef2da3dc1061a1e77bbccf741f0aa6c6e` (originally based on Lierda's SSD1306 example), carried via `tangeai/xiaotai-esp32@v0.5.5` (`781dcd4a176f4f5ea9b53eeb391b3133e85fd581`) `sdk/themes/xiaotai_theme_mono128/src/mono_glyph5.c` with the glyph table separated from the pixel renderer; retain the Lierda Science & Technology Group Co., Ltd. (2023) and Shenzhen Tange Intelligent Technology Co., Ltd. (2026) copyright and Apache-2.0 license notices |
| Round display initialization table in `hal/drivers/gc9a01/init.h` | Distributed with the repository | Apache-2.0 | Derived from Espressif [`esp_lcd_gc9a01.c`](https://github.com/espressif/esp-bsp/blob/901d9481034e2095a2faf8a72f4ecf05680ddd71/components/lcd/esp_lcd_gc9a01/esp_lcd_gc9a01.c) at commit `901d9481034e2095a2faf8a72f4ecf05680ddd71` (original file SHA-256 `4cb0dcf98f7b5a8932d0b406db4b4caa6399efecb98747b0b4a313a5da19f82e`). Adapted `vendor_specific_init_default[]` to inline parameters and omit zero delays; retain the upstream copyright and license notices |
| IDF managed components | Subject to each component license | 待确认 | Vendor components pinned by `dependencies.lock`. Keep each component's LICENSE and NOTICE |

The locally referenced Voicute source is commit `61e76c5a12ac33da0def7bceba2e07228ad03e63`.

## WeChat call authorization prompt

`product/assets/audio/prompts/wechat_auth_guide_8k.wav` · “请先在小程序授权微信通话”

SHA-256 `d85a32270ac9a813f43f5be92b24887f7ddc63ccea21f3f4b9597ad16c9f4195`

Only the generated WAV is distributed. The model, voice weights and tools are external.

- [Kokoro](https://github.com/hexgrad/kokoro) (`Apache-2.0`), [Kokoro-82M-v1.1-zh](https://huggingface.co/hexgrad/Kokoro-82M-v1.1-zh/tree/01e7505bd6a7a2ac4975463114c3a7650a9f7218) · [ONNX 6cc0f0d](https://huggingface.co/onnx-community/Kokoro-82M-v1.1-zh-ONNX/tree/6cc0f0d2ebe369a68b0df87c2b65c1af8c0ac3e3). The original weights and the ONNX export including `voices/zf_001.bin` are licensed under `Apache-2.0`.
- [ONNX Runtime 1.32.0](https://github.com/microsoft/onnxruntime/tree/v1.32.0) (`MIT`, CPU). Offline synthesis at speed 1.35. Resample 24 kHz to 8 kHz with SciPy 1.18.1 `resample_poly(1, 3)`, apply a zero-phase fourth-order 65 Hz Butterworth high-pass filter, keep samples `[1686:18387]`, fade both ends linearly over 160 samples and normalize RMS to 3594 before rounding to mono PCM16 LE.

## AP provisioning prompt

`product/assets/audio/prompts/ap_provisioning_guide_8k.wav` · “已进入配网模式，请连接小钛热点”

8 kHz mono signed PCM16 LE WAV, 44-byte header, 18,480 samples, 2.31 s, 37,004 bytes.

SHA-256 `889c451000f3a3fc02799ad34448ff6aacc4a976e0a458f5085c7b818de82342`

Only the generated WAV is distributed. The model, voice weights and tools are external.

- [Kokoro](https://github.com/hexgrad/kokoro) (`Apache-2.0`), [Kokoro-82M-v1.1-zh](https://huggingface.co/hexgrad/Kokoro-82M-v1.1-zh/tree/01e7505bd6a7a2ac4975463114c3a7650a9f7218) · [ONNX 6cc0f0d](https://huggingface.co/onnx-community/Kokoro-82M-v1.1-zh-ONNX/tree/6cc0f0d2ebe369a68b0df87c2b65c1af8c0ac3e3). The original weights and the ONNX export including the Mandarin female voice `voices/zf_001.bin` are licensed under `Apache-2.0`.
- [ONNX Runtime 1.32.0](https://github.com/microsoft/onnxruntime/tree/v1.32.0) (`MIT`, single-threaded CPU). Offline synthesis at speed 1.35. Resample 24 kHz to 8 kHz with SciPy 1.18.1 `resample_poly(1, 3)`, apply a zero-phase fourth-order 65 Hz Butterworth high-pass filter, keep samples `[1680:20160]`, fade both ends linearly over 160 samples and normalize RMS to 3594 before rounding to mono PCM16 LE.

## Optional local wake word detection

The [Voicute audio front end and classifier](https://github.com/voicute/onnx-wakeword/tree/8002ba9a14d80c0f71447920d3f1c8ee986b1432/esp32/idf/voicute) use the [MIT license](core/media/sense/third_party/voicute-kws/LICENSE).

The original `mel_filterbank.h` at `8002ba9a14d80c0f71447920d3f1c8ee986b1432` has SHA-256 `6c4c0fb990de06dfa61c99c3050e0a11b30ce077e2619789c1d465abe6137c15`.

The [source records](core/media/sense/third_party/voicute-kws/provenance.json) identify the existing copy with identical coefficients. This entry covers only the referenced files and leaves the ESP32 subset above unchanged.

Verify the [model and classifier head](core/media/sense/third_party/voicute-kws/wake_profiles.json) as a pair. Voice R2 uses project-owned assets. Users obtain the external model under a separate license. Only its checksums are recorded here.

Build the [optional runtime dependencies](core/media/sense/third_party/voicute-kws/kws-runtime-sources.txt) from Git and retain their licenses. To verify each manifest, check out the specified commit and run `git ls-tree -r -z HEAD | sha256sum`.

| Source and commit | License | Git file manifest SHA-256 |
| --- | --- | --- |
| [TensorFlow Lite Micro](https://github.com/tensorflow/tflite-micro/tree/964e43d7ee3e82fe6abb6075b7f50506eafce79b) `964e43d7ee3e82fe6abb6075b7f50506eafce79b` | [Apache-2.0](https://github.com/tensorflow/tflite-micro/blob/964e43d7ee3e82fe6abb6075b7f50506eafce79b/LICENSE) | `6817e26464f5db03523f08f17e367d321414a7418f4a4261f0123bb7b8f737a7` |
| [FlatBuffers](https://github.com/google/flatbuffers/tree/187240970746d00bbd26b0f5873ed54d2477f9f3) `187240970746d00bbd26b0f5873ed54d2477f9f3` | [Apache-2.0](https://github.com/google/flatbuffers/blob/187240970746d00bbd26b0f5873ed54d2477f9f3/LICENSE) | `a5146f2d0c182f66eaa49e25ea127a60f835cfb2cb6195924cfeb3d6eeca777b` |
| [KissFFT](https://github.com/mborgerding/kissfft/tree/7bce4153c6bc8aba2db0e889e576f9d00505cbe1) `7bce4153c6bc8aba2db0e889e576f9d00505cbe1` | [BSD-3-Clause](https://github.com/mborgerding/kissfft/blob/7bce4153c6bc8aba2db0e889e576f9d00505cbe1/LICENSES/BSD-3-Clause) | `37633006b38debe37ef03925c079ae24956cef3a2c06d6f5ff428679b957d7d6` |
| [printf](https://github.com/eyalroz/printf/tree/f8ed5a9bd9fa8384430973465e94aa14c925872d) `f8ed5a9bd9fa8384430973465e94aa14c925872d` | [MIT](https://github.com/eyalroz/printf/blob/f8ed5a9bd9fa8384430973465e94aa14c925872d/LICENSE) | `4ca4f5d72eb7a0ff591ae09f72d9f2e34c22485935ff464d25022c6bd3991c6d` |

The [78/xiaozhi-wake](https://github.com/78/xiaozhi-wake/tree/1f78092c90296c6e5c38625522ee0d9111d89275) C99 inference engine uses the [MIT license](core/media/sense/third_party/xiaozhi-wake/LICENSE). The [source records](core/media/sense/third_party/xiaozhi-wake/provenance.json) cover the sources, headers and license at commit `1f78092c90296c6e5c38625522ee0d9111d89275`.

The [pretrained model manifest](core/media/sense/third_party/xiaozhi-wake/models_manifest.json) records external download URLs and checksums. This repository does not distribute `.xzwk` files. [Upstream](https://github.com/78/xiaozhi-wake/blob/1f78092c90296c6e5c38625522ee0d9111d89275/README.md) lists LibriSpeech (CC BY 4.0), AISHELL-1/3 (Apache-2.0), AliMeeting (CC BY-SA 4.0) and Synthetic RIR (MIT), with no noncommercial (NC) datasets. Closed-source commercial products can avoid CC BY-SA 4.0 by training replacement weights with the upstream [training/](https://github.com/78/xiaozhi-wake/tree/1f78092c90296c6e5c38625522ee0d9111d89275/training) pipeline and independently selected data.

## External JL701N development environment

Developers obtain the Byle AI Audio UI SDK and ByleStudio toolchain under the vendor's terms. This repository records the [versions and digests](third_party/byle-sdk.pin), verification tools and [setup instructions](port/byle/README.md).

The replay test uses nine templates from [Build 31](https://github.com/tangeai/xiaotai/tree/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party) in a temporary local clone. This repository does not distribute the vendor SDK, toolchain or patched sources.

## JL701N development package

The `development` section of the [source manifest](net/rtc/sources.json) records a TiRTC Nano 2.7.0 mini CI build from the publisher.
`commit` identifies the TiRTC source, `sdk_commit` identifies the vendor SDK, and `build` names the original build.

The code owner reviews the URL and digests. Hashes verify integrity. Only the publisher's channel is accepted.
The repository contains the record only. Switch to the publisher's release and revalidate before shipping.

Run `python3 tools/tirtc_sources.py url jl701n-nano-mini-ci` and download the original archive outside the repository.
Run `python3 tools/tirtc_sources.py verify jl701n-nano-mini-ci <archive>` to verify the archive, library, headers and build metadata.

`check` only checks manifest rules and the repository binary policy. ESP-IDF selection and release downloads exclude this build.

## BK7258 vendored migration package

The `vendored` section of the [source manifest](net/rtc/sources.json) records the BK7258 TiRTC-Nano 2.6.3 mini build (entry `bk7258-avdk3.1.1.10-mini`, source package `tirtc__beken-bk7258__gcc-arm-none-eabi-10.3-2021.10__v2.6.3__mini`).

This entry tracks the 2.1 in-repository artifact at `platforms/beken/third_party/tirtc` during 3.0 migration; `net/rtc/` carries no binary library files.

- Target chip and ABI: BK7258, ARM Cortex-M33 (ARMv8-M Mainline), `eabi-hard-float` (`-mfpu=fpv5-sp-d16 -mfloat-abi=hard`), built against official `bk_avdk_smp` `release/v3.1.1.10` (`398cab28b938e69ba2071a597daf00845dd080b6`) with `gcc-arm-none-eabi-10.3-2021.10` (GCC 10.3.1).
- Digest scope: the manifest pins exact SHA-256 digests for `lib/libTiRTC.a` (`77b2b91c1d98cfd3035b61d3f453541deff0eacc3b7df34fada1d55abcc55478`), `manifest/build-info.env`, `README.md`, and all five headers under `include/tirtc/`. Because no verified publisher archive URL or outer archive digest is available yet, `upstream_archive_url` and `upstream_archive_sha256` are explicitly `null` (never fabricated and never substituted with the static library digest).
- Capabilities and constraints: this mini archive omits `TiRtcEnableAudioJitterBuffer` (3.0 builds pass private `XIAOTAI_TIRTC_HAS_JITTER=0` to omit the symbol reference), disables HTTPS/DTLS/SCTP, and links against the official AVDK `psa_mbedtls` component (Mbed TLS 3.5.2).
- License and replacement note: the maintainer confirms the TiRTC SDK is project-owned and may be redistributed (SPDX identifier remains `待确认` as in the table above). Replace this migration record with a verifiable publisher release archive and re-verify its outer archive digest when available.

Run `python3 tools/tirtc_sources.py check` offline to validate manifest rules, the `net/rtc/` no-binary policy, and every pinned SHA-256 and `build-info.env` field in the BK7258 vendored directory.

Run `python3 tools/tirtc_sources.py locate bk7258-avdk3.1.1.10-mini --json` or `python3 tools/tirtc_sources.py verify bk7258-avdk3.1.1.10-mini platforms/beken/third_party/tirtc` to inspect or verify this entry directly. ESP-IDF selection and `fetch` exclude this entry.

## Local builds for embedded Linux

The SHA-256 values cover the upstream source archives. Run `sha256sum <filename>` before extraction. Only the source references are tracked here. Keep archives and build outputs local.

| Source and version | Applicable license | SHA-256 |
| --- | --- | --- |
| [Eclipse Mosquitto 2.0.18](https://mosquitto.org/files/source/mosquitto-2.0.18.tar.gz) | [EDL-1.0](https://github.com/eclipse-mosquitto/mosquitto/blob/v2.0.18/edl-v10) (BSD-3-Clause) | `d665fe7d0032881b1371a47f34169ee4edab67903b2cd2b4c083822823f4448a` |
| [Opus 1.3.1](https://downloads.xiph.org/releases/opus/opus-1.3.1.tar.gz) | [BSD-3-Clause](https://github.com/xiph/opus/blob/v1.3.1/COPYING) | `65b58e1e25b2a114157014736a3d9dfeaad8d41be1c8179866f144a2fb44ff9d` |
| [libjpeg-turbo 3.2.1](https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.1/libjpeg-turbo-3.2.1.tar.gz) | [IJG, BSD-3-Clause](https://github.com/libjpeg-turbo/libjpeg-turbo/blob/3.2.1/LICENSE.md) | `c27ad72a68da151177929aa969ae773a2da5ac2af9ce946079314fdac8cece7f` |

- Build only the MQTT client library `libmosquitto`. We select EDL-1.0 (BSD-3-Clause) exclusively under the [upstream dual license](https://github.com/eclipse-mosquitto/mosquitto/blob/v2.0.18/LICENSE.txt). Retain `LICENSE.txt`, `edl-v10` and copyright notices.
- Use `libopus` for audio coding and keep `COPYING`.
- Use the `libjpeg` API for JPEG decoding with the TurboJPEG API and command-line tools disabled. Retain `LICENSE.md`, `README.ijg` and the required Independent JPEG Group acknowledgment.

  > This software is based in part on the work of the Independent JPEG Group.

## System shared libraries

The embedded Linux HTTP client uses `libcurl >= 7.85` from the target system. The reference system uses OpenSSL for TLS and cJSON for JSON parsing.

Cross-compile with the SDK headers and shared libraries that match the target system. HTTPS uses the target system’s CA trust store by default. This repository does not distribute these libraries or a CA bundle.

The table identifies the versions in the reference SDK and the SHA-256 hashes of their upstream source archives. Obtain hashes of the shared libraries from the system vendor. Deploy compatible versions maintained by the vendor.

| Source and version | Applicable license | SHA-256 |
| --- | --- | --- |
| [libcurl 8.4.0](https://curl.se/download/curl-8.4.0.tar.xz) | [curl](https://github.com/curl/curl/blob/curl-8_4_0/COPYING) | `16c62a9c4af0f703d28bda6d7bbf37ba47055ad3414d70dec63e2e6336f2a82d` |
| [OpenSSL 1.1.1v](https://github.com/openssl/openssl/releases/download/OpenSSL_1_1_1v/openssl-1.1.1v.tar.gz) | [OpenSSL](https://github.com/openssl/openssl/blob/OpenSSL_1_1_1v/LICENSE) | `d6697e2871e77238460402e9362d47d18382b15ef9f246aba6c7bd780d38a6b0` |
| [cJSON 1.7.15](https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.15.tar.gz) | [MIT](https://github.com/DaveGamble/cJSON/blob/v1.7.15/LICENSE) | `5308fd4bd90cef7aa060558514de6a1a4a0819974a26e6ed13973c5f624c24b2` |

## Embedded Linux application sources

| Component | Pinned source | Notices |
| --- | --- | --- |
| Device reference | [C device example in tirtc-server-example](https://github.com/tangeai/tirtc-server-example/tree/546c6d7e5045af1840859fc9bdf385166ab2fe53/thing-connect/device-sim/device-sim-c) | [MIT](port/linux/rv1106/third_party/device-core-MIT.txt) and [upstream notices](port/linux/rv1106/third_party/device-core-NOTICES.md) |
| XiaoTai expressions for large displays | [UI sources, revisions and SHA-256 hashes](app/companion_ui/large/third_party/xiaotai-face-source.json) | [UI and font notices](app/companion_ui/large/third_party/ui-notices.md). The expression code uses the [MIT license in the UI directory](https://github.com/tangeai/xiaotai-lierda/blob/a860a2857d405b297843c77ec6acda5a6c9049c1/examples/NT26FxDx_OpenKit/tirtc_pro/ui/LICENSE). |
| Luckfox Pico Ultra W reference system | [Luckfox SDK](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1) | [Build configuration and local image checksum](port/linux/rv1106/third_party/firmware-baseline.json). Obtain images and vendor libraries under the vendor’s terms. |
| [GC2145 VGA RGB565 BE register table](hal/drivers/gc2145/gc2145.c) | [Espressif esp_cam_sensor @ `45aa0fd2b4dada59e2a4ab5660935a0d841c1955`](https://github.com/espressif/esp-video-components/blob/45aa0fd2b4dada59e2a4ab5660935a0d841c1955/esp_cam_sensor/sensors/gc2145/private_include/gc2145_dvp_8bit_20Minput_640x480_rgb565_be_15fps_windowing.h); original file SHA-256: `0830587a030a551aa4a5a9a4c68eccfd3b65c4ce2f55a9f77d53c3d753bf1738` | Copyright 2025 Espressif Systems (Shanghai) CO LTD; `Apache-2.0` |
