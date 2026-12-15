# Luckfox Pico Ultra W

[Back to supported boards](../README.en.md) · [Project guide (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/README.md)

[中文](README.md) · [English](README.en.md)

Board ID `rv1106`. The reference setup uses a Luckfox Pico Ultra W, a 720×720 capacitive touchscreen, and an MIS5001 camera.

The [first-board probe report](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json) lists wiring, pending hardware checks and the tests run on each package.

![Luckfox Pico Ultra W with touchscreen and camera connected](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/assets/luckfox-pico-ultra-w.png)

## Flashing

For a new board, use the Luckfox tools to write a matching Buildroot `update.img` to eMMC. Once Linux starts, install the built application package over USB ADB. Use the same ADB installation procedure for application updates.

See [First-time flashing (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/flash.md) · [Application installation and updates (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md)

## First use

Tap the Wi-Fi icon on the home screen to connect, then bind the board to a XiaoTai account using its verification code. [Features and operation (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md)

## Specifications

| Item | Reference configuration |
| --- | --- |
| Chip and system | Rockchip RV1106, eMMC, Buildroot Linux |
| Display and touch | 720×720 RGB capacitive touchscreen |
| Camera | MIS5001 |
| Networking | Ultra W Wi-Fi |

## Audio and video parameters

The reference board uses the onboard microphone and speaker output. See [Features and operation (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md) for camera, call, and live-view capabilities.

## Environment and dependencies

Use Ubuntu and matching Luckfox Buildroot and TiRTC SDKs. Set `SDK_ROOT` and `TIRTC` before building. [Build environment and SDK versions (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/build.md)

## Schematics and hardware information

The [official Luckfox RV1106 documentation](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/) covers board models, wiring, and eMMC flashing tools.

## Development

See the [Project guide (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/README.md) for the source layout and [Application development (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/development.md) for a change-and-test example.

## Build

From the repository root:

```bash
python3 tools/build.py --board rv1106
```

The application package is written under `firmware/rk/rv1106/luckfox-pico-ultra-w/dist/`. [Build and package instructions (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/build.md)

## Test

Check the service status after installation. Verify touch, Wi-Fi, binding, AI chat, and the media features involved in the change. [Installation validation (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md)

## Troubleshooting

If ADB cannot find the board, confirm it booted normally. For installation, updates, and logs, see [Deployment (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/deploy.md).

## Validation and known limitations

See [Features and operation (Chinese)](../../../firmware/rk/rv1106/luckfox-pico-ultra-w/docs/features.md) for supported features, required platform configuration, and media limitations. Hardware validation applies to the recorded board, system image, application package, and test scope.
