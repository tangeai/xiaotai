<!-- SPDX-License-Identifier: MIT -->
# Flash and install on Luckfox Pico Ultra W (Windows)

[中文](flash.md) · [English](flash.en.md)

For **RV1106 Ultra W with eMMC**, a 720×720 panel, GT911 touch and an MIS5001 camera. On a new board, flash the Luckfox system first, then install Xiaotai. **Flashing erases user data. Back up first.** Use the board guide to upgrade an existing installation.

## 1. Download

- [Official Luckfox image](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [Alternative Baidu link](https://pan.baidu.com/s/1Mhf5JMpkFuZo_TuaGSxBYg?pwd=2sf8) (code `2sf8`). Select the Buildroot image `Luckfox_Pico_Ultra_W_EMMC_250607.zip`. Check both the W suffix and the date. [Image overview](https://wiki.luckfox.com/Luckfox-Pico-RV1106/Getting-Started/overview/)
- [Rockchip USB driver](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip) · [SocToolKit](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip) · [Platform-Tools for Windows (ADB)](https://developer.android.com/tools/releases/platform-tools) · [Xiaotai test application](https://github.com/tangeai/xiaotai/raw/refs/heads/feat/rv1106-smart-terminal/boards/luckfox/pico-ultra-w/download/xiaotai-3.0.0-dev-r9b.zip)

## 2. Flash the system

1. Install the USB driver and restart Windows. Extract the system image and flashing tool. With power off, attach the screen, touch cable, camera and antenna. Leave the board offline.
2. Run SocToolKit as administrator and select **RV1106**. Hold **BOOT** while plugging in the USB data cable. Release it when **MaskRom** or **Loader** appears.
3. Select **Firmware**, open the extracted `update.img` and click **Upgrade**. Leave power connected until the tool reports success. Boot normally. [Illustrated instructions](https://wiki.luckfox.com/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

The image includes the loader, U-Boot, kernel, drivers and filesystems. Flash it as one file. If your custom `update.img` already includes Xiaotai, go straight to checking the UI.

## 3. Install Xiaotai

1. Keep the PC online. Unzip the application. Place the extracted `platform-tools` folder next to `install.cmd`. Connect just this board and boot normally **without pressing BOOT**.
2. Run `install.cmd` and press **Y**. After **Success**, power cycle the board. Connect to 2.4 GHz Wi-Fi, follow the pairing prompts, swipe between screens and try an AI conversation.

This installer requires a fresh official 250607 image. It fetches and verifies the audio configuration, CA bundle and license, then uses libraries already on the board. The next boot disables factory SSH, Telnet, SMB, RTSP preview and test sound. USB debugging and system time synchronization stay enabled.

If the board is missing, check the driver, cable and USB passthrough. For missing touch, disconnect power before reseating the cable. Then [enable TouchScreen](https://wiki.luckfox.com/Luckfox-Pico-Ultra/RGB-Screen/) with `luckfox-config` if needed. The reference panel uses address `0x14`.
