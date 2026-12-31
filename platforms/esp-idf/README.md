# ESP-IDF platform project

This directory documents legacy S3 and P4 components. For 3.0, use the [shared ESP-IDF project](../../firmware/esp-idf/app/) and [chip selection guide (Chinese)](../../firmware/esp-idf/common/chips/README.md#单板构建与验证包).

The shared build selects TiRTC from `--tirtc-dir`, then `XIAOTAI_TIRTC_DIR`, then `tirtc-sdk/<component ID>`. Use `--tirtc-dir=` to disable automatic selection. The [3.0 adapter](../../net/rtc/tirtc/) owns SDK calls.

## Legacy projects

The S3 and P4 migration targets **ESP-IDF v6.1.1**, commit
`051e4c4eb20346e043cdd47bc388fde75ff8af63`. Source
`tools/activate_esp_idf.sh` from the repository root and check `idf.py --version`.
The installer and build dispatcher use `$HOME/esp/esp-idf-v6.1.1` and
`$HOME/.espressif-v6.1.1` for 2.0.0.

XiaoTai 1.x uses ESP-IDF 5.5.x from the corresponding maintenance source.

Both P4 Mini archives for XiaoTai 2.0.0 target IDF 6.1.1. The supplied S3 TiRTC binary was compiled by its vendor with IDF 6.0.3.
These packages use bundled crypto and require HTTP for the TiRTC service endpoint.
Hardware validation on v6.1.1 is pending.

ESP32-S3 and ESP32-P4 share a platform family but use target-specific TiRTC
archives and toolchains. The component map below applies to those original projects.

The platform adapter owns FreeRTOS, ESP-IDF networking/storage, allocation
capabilities, and target startup. A board adapter owns GPIO, buses, codecs,
display, touch, camera, DMA, clocks, and power sequencing. Product protocol and
session state remain outside both.

The Waveshare ESP32-P4 4.3-inch project compiles `waveshare_p4/hardware_board.c`
and uses its shared `hardware_board.h` interface.

It also compiles the family-owned `waveshare_p4/call_video_renderer.c`; the
target retains `call_video_renderer_config.h`, so viewport, reservoir and
scheduling choices stay explicit without duplicating the renderer state machine.

Its board-specific BSP, display and audio facts live under `boards/waveshare/`;
shared family wiring and camera defaults live in `waveshare_p4/board_defaults.h`.
The original project-local config headers remain compatibility includes.

The LCKFB SZPI ESP32-S3 media and product
components compile I2C/PCA9557, camera, I2S/codec, display and touch adapters
from `boards/lckfb/esp32s3/`; AEC, codec transport, session and LVGL page
policy remain in the shared components.

LCKFB S3 and Waveshare P4 4.3
projects use the SDK-neutral `../common/include/xiaotai_board_audio.h`
interface for lifecycle, PCM operations, and semantic capture layout.

SZPI
additionally uses `xiaotai_board_camera.h`, which keeps vendor frame types
inside board implementations while making borrowed-frame ownership explicit.

All ESP-IDF projects compile the single NVS credential adapter in
`components/runtime_config`; project-local component directories are only thin
ESP-IDF registration entries and do not own another copy of the implementation.

LCKFB S3 and P4 4.3 likewise compile the full discovery/HTTP/MQTT client
from `components/platform_client`, instead of treating the SZPI project as a
source library.

The shared `starter_button` component owns debounce and the AI-toggle intent,
while `xiaotai_board_button.h` and each selected board adapter own GPIO setup
and active-level normalization. No shared button policy contains board GPIOs.

The legacy LCKFB S3 and P4 4.3 projects also compile the full TiRTC SDK boundary from
`components/starter_tirtc`; their project-local components are registration
shims only.

Their shared session arbitration and diagnostic console likewise live in
`components/starter_runtime` and `components/starter_console`. This keeps the
product state machine independent of whichever board project was ported first.

The common SoftAP/STA and captive-DNS implementation is in
`components/wifi_manager`.

The shared XiaoTai startup composition root and its product Kconfig are under
`main`; target projects only register it and declare genuinely target-specific
component dependencies such as `p4_hardware`.

The shared rich-product media contract, AEC boundary, anti-alias resampler and
AI pre-roll queue live in `components/starter_media_common`. Each board keeps
its own `starter_media.c` for codec, camera, DMA and power sequencing and
compiles those common algorithms into that board-owned component.

The Voicute wake engine is canonical in `components/starter_voice`; each target
wrapper supplies its own model bundle (`head.h` plus the embedded TFLite file),
so engine policy is shared without preventing board/product model variants.

Product UI, session presentation and generated fonts are canonical in
`components/starter_product`. Target wrappers inject board display dependencies
and the selected prompt/ring asset bundle; display buses and power sequencing
remain in board adapters.

Build and hardware verification belong to each board's release record, not to
this directory description. BK audio also consumes the common lifecycle and
PCM contract; its other peripherals remain behind Beken-specific board adapters.

The CoreS3-Lite project uses the same product/runtime and the canonical S3 media
pipeline in `components/starter_media_s3`. LCKFB's previous media source paths
remain compatibility symlinks.

M5 power, audio, camera, display and touch live
under `boards/m5stack/cores3-lite`; the sole ILI9342C configuration selects panel
commands.

GPIO0 remains I2S MCLK, so this touch board's optional button startup
succeeds without creating a GPIO polling task. Board identity is injected by
the selected runtime component instead of inheriting LCKFB's reported name.
