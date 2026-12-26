# Luckfox Pico Ultra W · RV1106

[中文](README.md) · [English](README.en.md) · [Architecture and integration, Chinese](architecture.md)

Connect a 720×720 touchscreen and an MIS5001 camera to the eMMC version of the Pico Ultra W to build a Linux audio and video terminal.

Tap the face to talk to the AI assistant. Use Contacts to call another device or make a WeChat voice or video call. The terminal also supports push-to-talk rooms, live video and two-way audio from a linked browser.

<img src="../../../docs/images/boards/luckfox-pico-ultra-w.webp" alt="Luckfox Pico Ultra W connected to the MIS5001 camera, antenna and square touchscreen showing the home screen" width="300">

The board ID is [`luckfox-pico-ultra-w`](../../../boards/luckfox/pico-ultra-w/board.json) and the product is [`companion`](../../../products/companion/product.json). The 3.0 port is under development. Review the [hardware checks](#verification-and-known-limitations) before deployment.

## Build the USB kit

[Prepare the Luckfox SDK](#prepare-the-luckfox-sdk) once on Linux. If you have a matching build at `~/luckfox-pico`, use it directly. For a different location, set `export SDK_ROOT=/path/to/sdk`. The first build needs internet access.

Select **Code → Download ZIP** on GitHub and extract the source, or use your existing checkout. In the repository root, set up the font renderer once. This uses the pinned Pillow wheel for Ubuntu x86_64 with Python 3.10 or 3.12.

```bash
python3 -m venv --system-site-packages build/rv1106-venv
. build/rv1106-venv/bin/activate
python3 -m pip install --only-binary=:all: --require-hashes -r app/companion_ui/large/tools/requirements.txt
python3 tools/build_rv1106.py
```

In a new shell, activate the environment and repeat the last two commands. The builder checks the [Noto Sans SC source](../../../app/companion_ui/large/assets/fonts/manifest.json) and glyph coverage. Set `XIAOTAI_UI_FONT` to use a matching local TTF.

With the pinned renderer, the builder verifies all five generated files against their SHA-256 hashes. Other versions can render different pixels. The build reports any differences and records the actual hashes in `fonts/rendered.json`.

Xiaotai uses the board’s system trust store. [Check the system CA file before installation](../../../boards/luckfox/pico-ultra-w/flash.en.md). The stock 250607 image may require separate provisioning.

Transfer **`port/linux/rv1106/dist/xiaotai-ultra-w.zip`** to Windows. Check its SHA-256 against the build output and extract it.

A successful build replaces the previous local ZIP. A failed build leaves the old file in place.

The [builder](../../../tools/build_rv1106.py) checks the Luckfox SDK, fetches the [registered TiRTC package](../../../net/rtc/sources.json), compiles the dependencies and application, and verifies the local kit. Set `TIRTC` to reuse a matching extracted SDK. Downloaded sources are cached under `build/rv1106-deps/`.

- The default includes Voice R2 wake detection and RGA scaling. Enable wake detection in Settings after binding.
- To build the fall detection interface, set `RKNN_INCLUDE` to the authorized directory containing `rknn_api.h`. The device also needs the [matching runtime and model](#build).
- Use `python3 tools/build_rv1106.py --basic` for touchscreen AI chat, calls and live view without voice wake, RGA or RKNN.

## Install the application

- **New board**. [Build the USB kit](#build-the-usb-kit), then [flash the 250607 system, enable touch and install Xiaotai](../../../boards/luckfox/pico-ultra-w/flash.en.md) on Windows. Skip the update commands below.
- **Custom full image**. [Build the app](#build), then [create a full image](#create-the-full-image) to include Xiaotai in `update.img`. Flashing erases user data.
- **Compatible Buildroot already installed**. [Build](#build) a complete `<label>.tar` with `--package`. This preserves the existing partitions, kernel, drivers and image settings. The `app.tar` inside the USB kit relies on libraries from a clean 250607 image and cannot be used as a standalone update.

Back up the previous application, init script, DHCP hook and private state with their original permissions. Verify the SHA-256 of the archive on the development host. Transfer the plain tar file to a protected board directory.

In a root shell, using the actual package label, run the following commands.

If space is limited, use a separate trusted file system for the archive and extraction. Keep the active release and state intact.

The first installer command only validates the package and checks space. Its estimate is a lower bound. Leave additional room for file system overhead and runtime data. Stop on insufficient space.

```sh
set -eu
label=xt3-local
work=$(mktemp -d /userdata/xt-install.XXXXXX)
tar xf "/userdata/$label.tar" -C "$work"
(cd "$work/$label" && sha256sum -c SHA256SUMS)
sh "$work/$label/scripts/install-on-board.sh" --check-space "$work/$label"
# Install only after the space check passes with room to spare.
sh "$work/$label/scripts/install-on-board.sh" "$work/$label"
```

The installer preserves the previous link and checks the new application before switching. It restarts a running service and attempts rollback on local readiness failure. If previously stopped, start it explicitly with `/etc/init.d/S95luckfox-tirtc start`.

## First use

Check `/etc/init.d/S95luckfox-tirtc status`, join Wi-Fi and wait for a valid clock. Existing devices reuse their saved identity.

For a new device, enter the on-screen code on the [binding page](https://xiaotai.chat/bind) or in the companion mini program. Keep the code private. By default, a valid cloud grant completes binding automatically.

After an upgrade from the previous device app, explicitly enable sound detection, speech playback and wake detection as needed. Stored permissions are specific to the binding. Unbinding, a changed identity or mismatched permissions leave these features off. Volume and brightness are independent.

To require confirmation on the device, build with `XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=ON python3 tools/build_rv1106.py`. In this mode, accept only requests you initiated.

On a trusted local console, use `tirtcctl binding` to read the pending code. Once a grant arrives, run it again to obtain only the ticket. Use `tirtcctl bind-confirm TICKET` or `tirtcctl bind-decline TICKET` with the current nonzero ticket. Keep the code private.

Both identity fields must match the durable readback before a receipt is submitted. If delivery is uncertain, the worker retries the receipt once.

Tap the face to start a conversation. The green phone is a WeChat shortcut. Open contacts in the menu to choose a specific recipient.

Group intercom uses a six-digit room code. Leave the password blank for an open room or enter all four digits for a protected room. Closing the page suspends the audio session and keeps the membership. Command admission is asynchronous. Query status again for the result.

## Calls and monitoring

- Swipe left on the face page for the clock and right to return. If the display works but touch does not respond, check for Goodix under /proc/bus/input/devices and compare the gt911 counters in /proc/interrupts while touching the panel. Disconnect power before reseating the ribbon.
- The shortcut selects the first authorized WeChat entry in list order, preferring video when supported. Voice-initiated dialing requires a unique, currently authorized match. Enable camera upload explicitly during an AI session. Ending the session resets the switch.
- A bound viewer can request the live stream. Web audio output and microphone permissions are separate. An incoming call overlays the stream until the user answers. A viewer request during a call is rejected.
- Sound monitoring can submit sound events for cloud analysis. Enable it explicitly and return to the page to turn it off. Wake detection has a separate setting.
- Video analysis runs locally. Flame screening is available in the base profile. Fall detection needs the matching person model. Leave automatic calling off for local tests. Enabling it for an authorized contact can start a real WeChat video call. Both missed events and false positives are possible.
- Camera handover may delay the first frame. The monitor can be cancelled while waiting. The detector loads only after the first frame has been returned. Check video, flame and fall detection separately, including restarts after rotation or privacy changes.

### Local call controls

On a trusted console, run `/userdata/luckfox-tirtc/current/bin/tirtcctl --help`. Replace the uppercase placeholders below with the exact decimal digits returned by the terminal. Check `status` after each request. If a value expires, read the current state and confirm the target before retrying.

- Use the selected `ringing` entry’s `ticket` from `status` for `accept TICKET` or `reject TICKET`. Use the current `generation` for `hangup GEN` or `interrupt GEN`.
- Take `index` and `contacts_generation` from the same `contacts` or `wxcontacts` response for `call INDEX audio BOOK` or `wxcall INDEX video BOOK`.
- Use `room.action_generation` from `status` for `room ptt down ROOM` and `room ptt up ROOM`.

## Hardware and media

- ARMv7 Cortex-A7, Linux 5.10.160, uClibc 1.0.31 hard-float. The original probe detected about 7.28 GiB of eMMC. DDR capacity is unverified.
- The microphone records mono PCM at 16 kHz. Speaker output is stereo at 16 kHz. Calls use 8 kHz PCMA and AI sessions use 16 kHz Opus. Uplink uses H.264 at 15 fps. The normal mode is 1280×720. WeChat uses 960×720 with a default encoder rotation of 270°.
- After call confirmation, WeChat subscribes to audio stream 0 and, for video calls, video stream 1. Device-to-device calls use only audio stream 10 and leave the camera off. A browser receives streams 10 and 11 and returns audio on stream 14. See the [media contract](../../product/MEDIA_CONTRACT.md#产品功能与流编号).
- After a lost H.264 picture, transmission resumes on an IDR key frame with SPS and PPS. A silent source can trigger one camera restart after 550 ms. Failure to publish within three seconds stops the stream.
- Speaker volume in device settings applies to AI replies, calls, intercom and prompts. Zero mutes local playback. The microphone switch controls what the other person hears.
- Downlink JPEG uses a 720×512 viewport. Local monitoring takes bounded 640×480 NV12 frames.
- See the [board declaration](../../../boards/luckfox/pico-ultra-w/board.json) and [prior hardware probe](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json).

## Prepare the Luckfox SDK

Use Ubuntu 22.04 x86_64 and install the [vendor's SDK prerequisites](https://wiki.luckfox.com/Luckfox-Pico-RV1106/SDK/SDK-Image-Compilation/). Use a Linux filesystem and a path without spaces. Skip this step if you already have a matching build.

Select **RV1106_Luckfox_Pico_Ultra, eMMC, Buildroot** in `./build.sh lunch`. If `cmp` reports a difference, select the IPC configuration again. Run the build as a regular user.

See the [official SDK and toolchain sources and verification commands](../../../port/linux/rv1106/README.md#sdk-与交叉工具链) before running the vendor build.

```bash
sudo apt update
sudo apt install -y build-essential cmake git wget curl ca-certificates rsync patchelf nasm python3 python3-jsonschema python3-venv
git clone https://github.com/LuckfoxTECH/luckfox-pico.git "$HOME/luckfox-pico"
(
  set -e
  cd "$HOME/luckfox-pico"
  git checkout --detach 824b817f889c2cbff1d48fcdb18ab494a68f69d1
  ./build.sh lunch
  cmp .BoardConfig.mk project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk
  ./build.sh
)
```

Keep the sources, toolchain and full build output, including Buildroot curl 8.4.0, cJSON, OpenSSL, vendor media libraries and VQE configuration. Return to [Build the USB kit](#build-the-usb-kit). Review the [third-party notices](../../../THIRD_PARTY.en.md) before distribution.

## Build

For manual upgrades or custom system images, use the steps below. This board supports the `default` hardware variant. Linux applications have their own package format. Check the [third-party notices](../../../THIRD_PARTY.md) before distribution.

Use Linux with Python 3, CMake, build tools, patchelf and the vendor build dependencies. Select the Ultra eMMC Buildroot IPC configuration in the pinned SDK and run `./build.sh`. Set `SDK_ROOT` to that built tree and `TIRTC` to the extracted official rockchip-rv1103 standard 2.3.0 package.

For an offline build, point `TIRTC_ARCHIVE` and `LVGL_SOURCE` at the downloaded [official SDK](../../../net/rtc/sources.json) and [LVGL 9.5.0 source archive](../../../tools/firmware/lvgl_sources.json). The [build tool](../../../tools/linux_inputs.py) also verifies the five SDK inputs and the UI sources on cache hits.

```bash
python3 tools/tirtc_sources.py url rockchip-rv1103-linux
python3 tools/build.py --validate
python3 tools/build.py --board luckfox-pico-ultra-w
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/companion/product.json --package xt3-local
```

See [the shared startup project](../../../firmware/linux/README.md). Local packages go under `port/linux/rv1106/dist/`.

The application never installs or replaces system roots. Before installing, upgrading or creating a local eMMC image, check that `/etc/ssl/certs/ca-certificates.crt` is a nonempty PEM bundle of CA certificates owned by root and writable only by root. The image builder validates the existing file in the base system.

RGA, RKNN and wake inference are optional. The manual xt3-local build above omits wake models.

Choose at most one [verified pair](../../../core/media/sense/third_party/voicute-kws/wake_profiles.json). Use `--kws-voice-r2` with the repository's v9.3 Voice R2 model and head, or `--kws` with the original external `nihaoxiaotai-v9.3.tflite` and `head.h` in `KWS_INPUT`.

The build validates both files and selects the matching output quantization. On a new device, wake detection stays off until the user enables it. Set sensitivity after binding.

`--rga` selects the hardware scaler. `--rknn-include` selects the SDK header. The device still needs an authorized runtime at `/oem/usr/lib/librknnmrt.so` and matching model at `/userdata/tirtc/vision/yolov5.rknn`. Neither is bundled.

Room assignment is requested when entering the room screen, refreshing it explicitly or receiving an assignment change over MQTT. Startup, reconnect and a failed query do not trigger background polling. Reopen the screen to retry. A connected room renews its presence independently.

### Package the application for a fresh factory image

Use the full build output of the same SDK, including the libcurl 8.4.0 license file. The USB kit supports the base build and Voice R2. The installer checks the board, factory files and application hashes. [Package contents and checksums](../../../boards/luckfox/pico-ultra-w/download/README.md)

```bash
python3 port/linux/rv1106/scripts/pack_usb.py --sdk "$SDK_ROOT" \
  --package port/linux/rv1106/dist/xt3-local.tar \
  --output port/linux/rv1106/dist/xt3-local-usb.zip
```

### Create the full image

Use Linux, Python 3.11 or later, `binutils`, `e2fsprogs` and `device-tree-compiler`. Keep `output/image/` and Buildroot's `output/images/rootfs.tar` from the same clean Luckfox SDK build. Run this from the repository root and choose a new output directory.

```bash
python3 port/linux/rv1106/scripts/pack_emmc.py --sdk "$SDK_ROOT" \
  --package port/linux/rv1106/dist/xt3-local.tar \
  --output output/validation/3.0.0-candidate/rv1106
```

Substitute a package built with `--kws-voice-r2` for wake word support. The tool adds the application, startup script and network hook to copies, preserving the vendor bootloader and kernel.

Use USB for local debugging. The image disables vendor network logins, file sharing, RTSP camera preview and the startup test tone by default. The system handles time synchronization.

The kit contains `update.img`, `SHA256SUMS.txt`, build information and the [flashing guide](../../../boards/luckfox/pico-ultra-w/flash.en.md). The packer reads back and compares the partitions. Verify first boot on hardware and review [third-party terms](../../../THIRD_PARTY.en.md) before distribution.

## Test and troubleshoot

For a caption check, try “欸，我在呢。诶，你好呀！😊”. The 28 px font distinguishes 欸 and 诶. The display uses labels for unsupported emoji and Unicode codes for missing ideographs. The original message stays intact. See [font sources and generation](../../../app/companion_ui/large/third_party/ui-notices.md).

The [terminal test workflow](../../../.github/workflows/rv1106-terminal.yml) requires a C compiler, Python 3, pkg-config, jsonschema and development packages for cJSON, curl, JPEG, Mosquitto and Opus.

Run both terminal commands for complete coverage. The general repository check may skip cases if dependencies are missing.

```bash
python3 tools/check_3_0_boundaries.py
python3 tools/run_3_0_host_tests.py --jobs 1
python3 tools/run_terminal_tests.py --sanitize --jobs 2
python3 tools/run_terminal_tests.py --native --sanitize --jobs 2
bash tools/check.sh
```

On the board, check the library manifest, time and trusted CA bundle first. Keep certificate checks enabled. Restore the previous app, hook and init script together if rollback is needed.

After building the package, use `cmake --build build/luckfox-pico-ultra-w-companion --target xt_arm_tests` and run [the ARM harness](../../../tools/tests/terminal_arm.py) with `--build`, `--package` and `--sysroot`. The [Chinese guide](README.md#测试) gives the full commands.

These tests use the target libraries, temporary HTTPS and MQTT fixtures, simulated media input and the packaged application. They also exercise control commands, stored preferences, duplicate startup and graceful termination.

For each H.264 send or privacy revision, the media worker may reopen a silent camera once after 550 ms without a frame. The original three-second publishing timeout still applies. Check that a fresh key frame arrives when leaving privacy mode.

## Verification and known limitations

The application was installed in an isolated ARM userspace using the official 250607 partitions. Configuration and offline checks also ran on a physical board under temporary paths. These checks do not cover a fresh eMMC boot, a live call or camera recovery.

Host and emulator tests cover the ARM build, offline startup, simulated services, media ordering and LVGL rendering. A simulated device tree only exercises library loading and configuration. The following checks remain pending on hardware for this build.

| Area | Hardware check |
| --- | --- |
| Installation and recovery | Install, reboot, upgrade and roll back. Check the application version, binding and Wi-Fi state. |
| Display and sound | Swipe between the face and clock. Check brightness, volume, mute and persistence after a restart. |
| AI conversations | Measure the time from tap to first packet and first audible sound. Listen for the entire greeting. Interrupt repeatedly and check both the previous and next replies. |
| Camera and vendor process | Alternate monitoring and video calls. Verify first frames and key frames after camera serial interface (CSI) errors. Check ownership, recovery markers and release after a vendor process stop timeout. |
| WeChat calls | Initiate voice and video calls from both the device and the phone. Verify two-way audio and video orientation. Record stream IDs and first-packet times, then check video recovery after congestion. |
| Interoperability | With authorized test accounts, check device calls, rooms, web viewing, incoming calls, rapid redial and Wi-Fi recovery. |
| Optional models and endurance | Measure wake and detection accuracy, memory, temperature and repeated startup and shutdown. |

Record the board revision, application checksum, test mode, observations and recovery. Use the camera, microphone, alerts and outgoing calls only with permission.
