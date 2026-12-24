# Third-party assets

[中文](THIRD_PARTY.md) · [English](THIRD_PARTY.en.md)

See [Licensing and provenance](docs/licensing.en.md) for intake rules, allowed licenses, and source-record requirements.

This file records binaries distributed with the repository and firmware. The root MIT License covers project-owned source and documentation.

The maintainer confirms that the TiRTC SDK, the `nihaoxiaotai` wake model, and the prompts and ringtones are project-owned and may be redistributed. None of the rows below block public release.

| Asset | Distribution | License (SPDX identifier) | Source |
| --- | --- | --- | --- |
| TiRTC static libraries and headers in `platforms/**/third_party/tirtc/` and `firmware/**/components/tirtc_sdk/` | Project-owned; redistribution allowed | 待确认 | Each SDK package README and manifest. ESP32-S3, ESP32-P4, and BK7258 packages are 2.6.3 |
| `platforms/esp-idf/components/starter_voice/vendor/` | Distributed with the repository | 待确认 | ESP32 preprocessing and postprocessing subset of Voicute onnx-wakeword. Commit below |
| `product/assets/models/nihaoxiaotai/` and target-model copies in firmware projects | Project-owned; redistribution allowed | 待确认 | Project wake model and associated head data |
| Shared ESP32 `ui_font_cn_16.c`, `ui_font_cn_24.c`, P4 `main/ui/font/lv_font_cn_14.c`, and the 3.0 status screen's `app/status_panel/src/status_panel_cjk16.c` (16x16 one-bit GB2312 glyphs converted from `ui_font_cn_16.c` by `tools/generate_status_panel_cjk.py`) | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK SC Regular 2.004. Pinned source and hash: [font provenance](product/assets/fonts/noto-sans-sc/README.en.md). Keep that directory's OFL and copyright notice with distributions |
| BK7258 font generated in `platforms/beken/runtime/assets/xiaotai_ui_assets.c` | SIL OFL 1.1 | OFL-1.1 | Noto Sans CJK subset. See the [generation notes](platforms/beken/runtime/assets/README.md). Keep the [license and copyright notice](platforms/beken/runtime/assets/OFL-1.1.txt) with distributions |
| `product/assets/audio/` and retained prompt and ringtone copies in firmware projects | Project-owned; redistribution allowed | 待确认 | Prompts and ringtones embedded in the project |
| Precompiled H.264 libraries and associated components in the ESP32-P4 project | Distributed under the component license | Apache-2.0 | Binaries and headers carried by the board project. The component directory includes an Apache-2.0 LICENSE |
| `product/third_party/lua/` | MIT | MIT | Lua 5.4.9 interpreter and auxiliary API. See [vendored Lua notes](product/third_party/lua/README.md) for the hash and license. |
| `product/third_party/micropython/` | MIT | MIT | MicroPython 1.29.0 Embed, with the pinned source, checksum and license in the [vendor notes](product/third_party/micropython/README.md). |
| IDF managed components | Subject to each component license | 待确认 | Vendor components pinned by `dependencies.lock`. Keep each component's LICENSE and NOTICE |

The locally referenced Voicute source is commit `61e76c5a12ac33da0def7bceba2e07228ad03e63`.

## RV1106 application

The embedded Linux application reorganizes the [RV1106 reference snapshot](https://github.com/tangeai/xiaotai/tree/42a5a17dd530a006abae517dabee5986099d7389/firmware/rk/rv1106/luckfox-pico-ultra-w) for the 3.0 layers.

See the [version, source and checksum table](THIRD_PARTY.md#rv1106-用户态应用) and [retained component notices](port/linux/rv1106/THIRD_PARTY_NOTICES.md). Font data, pretrained models, manufacturer libraries and the CA bundle keep their own terms.

Optional wake builds use the [registered pairs](port/linux/rv1106/tools/wake_profiles.json). Voice R2 is a project asset. The original external v9.3 pair requires separate authorization.

The build obtains the pinned [curl CA bundle](https://curl.se/ca/cacert-2026-10-20.pem) and the complete [Mozilla Public License 2.0](https://www.mozilla.org/media/MPL/2.0/index.815ca599c9df.txt) together. Both are verified before packaging.

This local build records no distribution approval. Follow the repository's [licensing process](docs/licensing.en.md) before merging or distributing the application or a device image.
