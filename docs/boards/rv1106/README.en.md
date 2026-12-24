# Luckfox Pico Ultra W · RV1106

[中文](README.md) · [English](README.en.md) · [Architecture and integration, Chinese](architecture.md)

Connect a 720×720 touchscreen and an MIS5001 camera to the eMMC version of the Pico Ultra W to build a Linux audio and video terminal.

Tap the face to talk to the AI assistant. Use Contacts to call another device or make a WeChat voice or video call. The terminal also supports push-to-talk rooms, live video and two-way audio from a linked browser.

<img src="../../images/boards/luckfox-pico-ultra-w.png" alt="Luckfox Pico Ultra W connected to the MIS5001 camera, antenna and square touchscreen showing the home screen" width="300">

The board ID is [`rv1106`](../../../boards/luckfox/pico-ultra-w/board.json) and the product is [`smart-terminal`](../../../products/smart-terminal/product.json). The 3.0 port is under development. There is no public firmware release yet.

On a compatible Linux system, [build from source](#build) and [install the application](#install-the-application). Review the [hardware checks](#verification-and-known-limitations) before deployment.

## Install the application

Keep the existing compatible Buildroot installation, partition layout, sensor driver and IQ files. The application archive updates user space only.

For initial system provisioning, follow the [pinned vendor SDK](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1) for your hardware revision.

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
sh "$work/$label/scripts/install-on-board.sh" "$work/$label"
```

The installer preserves the previous link and checks the new application before switching. It restarts a running service and attempts rollback on local readiness failure. If previously stopped, start it explicitly with `/etc/init.d/S95luckfox-tirtc start`.

## First use

Check `/etc/init.d/S95luckfox-tirtc status`, join Wi-Fi, wait for a valid clock and bind the terminal through the on-screen flow. Confirm a new grant on the device only after entering the code yourself. The identity is persisted before the acknowledgement. An existing device reuses its private identity.

After an upgrade from the previous device app, explicitly enable sound detection, speech playback and wake detection as needed. Stored permissions are specific to the binding. Unbinding, a changed identity or mismatched permissions leave these features off. Volume and brightness are independent.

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

## Hardware and media

- ARMv7 Cortex-A7, Linux 5.10.160, uClibc 1.0.31 hard-float. The original probe detected about 7.28 GiB of eMMC. DDR capacity is unverified.
- The microphone records mono PCM at 16 kHz. Speaker output is stereo at 16 kHz. Calls use 8 kHz PCMA and AI sessions use 16 kHz Opus. Uplink uses H.264 at 15 fps. The normal mode is 1280×720. WeChat uses 960×720 with a default encoder rotation of 270°.
- Speaker volume in device settings applies to AI replies, calls, intercom and prompts. Zero mutes local playback. The microphone switch controls what the other person hears.
- Downlink JPEG uses a 720×512 viewport. Local monitoring takes bounded 640×480 NV12 frames.
- See the [board declaration](../../../boards/luckfox/pico-ultra-w/board.json) and [prior hardware probe](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json).

## Build

This board supports the `default` hardware variant. Linux applications have their own package format. Check the [third-party notices](../../../THIRD_PARTY.md) before distribution.

Use Linux with Python 3, CMake, build tools, patchelf and the vendor build dependencies. Select the Ultra eMMC Buildroot IPC configuration in the pinned SDK and run `./build.sh`. Set `SDK_ROOT` to that built tree and `TIRTC` to the extracted official rockchip-rv1103 standard 2.3.0 package.

```bash
python3 tools/tirtc_sources.py url rockchip-rv1103-linux
python3 tools/build.py --validate
python3 tools/build.py --board rv1106
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/smart-terminal/product.json --package xt3-local
```

See [the shared startup project](../../../firmware/linux/README.md). Local packages go under `port/linux/rv1106/dist/`.

For offline packaging, set `XT_TRUST_DIR` to the directory containing both `cacert.pem` and `MPL-2.0.txt` from the pinned [trust manifest](../../../port/linux/rv1106/config/trust/provenance.json).

RGA, RKNN and wake inference are optional. The default package includes no wake model.

Choose at most one [verified pair](../../../port/linux/rv1106/tools/wake_profiles.json). Use `--kws-voice-r2` with the repository's v9.3 Voice R2 model and head, or `--kws` with the original external `nihaoxiaotai-v9.3.tflite` and `head.h` in `KWS_INPUT`.

The build validates both files and selects the matching output quantization. On a new device, wake detection stays off until the user enables it. Set sensitivity after binding.

`--rga` selects the hardware scaler. `--rknn-include` selects the SDK header. The device still needs an authorized runtime at `/oem/usr/lib/librknnmrt.so` and matching model at `/userdata/tirtc/vision/yolov5.rknn`. Neither is bundled.

Room assignment is requested when entering the room screen, refreshing it explicitly or receiving an assignment change over MQTT. Startup, reconnect and a failed query do not trigger background polling. Reopen the screen to retry. A connected room renews its presence independently.

## Test and troubleshoot

For a caption check, try “欸，我在呢。诶，你好呀！😊”. The 28 px font distinguishes 欸 and 诶. The display uses labels for unsupported emoji and Unicode codes for missing ideographs. The original message stays intact. See [font sources and generation](../../../app/terminal/third_party/ui-notices.md).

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

After building the package, use `cmake --build build/rv1106-smart-terminal --target xt_arm_tests` and run [the ARM harness](../../../tools/tests/terminal_arm.py) with `--build`, `--package` and `--sysroot`. The [Chinese guide](README.md#测试) gives the full commands.

These tests use the target libraries, temporary HTTPS and MQTT fixtures, simulated media input and the packaged application. They also exercise control commands, stored preferences, duplicate startup and graceful termination.

For each H.264 send or privacy revision, the media worker may reopen a silent camera once after 550 ms without a frame. The original three-second publishing timeout still applies. Check that a fresh key frame arrives when leaving privacy mode.

## Verification and known limitations

Host and emulator tests cover the ARM build, offline startup, simulated services, media ordering and LVGL rendering. A simulated device tree only exercises library loading and configuration. The following checks remain pending on hardware for this build.

| Area | Hardware check |
| --- | --- |
| Installation and recovery | Install, reboot, upgrade and roll back. Check the application version, binding and Wi-Fi state. |
| Display and sound | Swipe between the face and clock. Check brightness, volume, mute and persistence after a restart. |
| AI conversations | Measure the time from tap to first packet and first audible sound. Listen for the entire greeting. Interrupt repeatedly and check both the previous and next replies. |
| Camera and vendor process | Alternate monitoring and video calls. Verify first frames and key frames after camera serial interface (CSI) errors. Check ownership, recovery markers and release after a vendor process stop timeout. |
| Interoperability | With authorized test accounts, check device calls, WeChat voice and video, rooms, web viewing, incoming calls, rapid redial and Wi-Fi recovery. |
| Optional models and endurance | Measure wake and detection accuracy, memory, temperature and repeated startup and shutdown. |

Record the board revision, application checksum, test mode, observations and recovery. Use the camera, microphone, alerts and outgoing calls only with permission.
