<!-- SPDX-License-Identifier: MIT -->
# Flash and install on Luckfox Pico Ultra W

[中文](flash.md) · [English](flash.en.md) · [Build from source](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/docs/boards/rv1106/README.en.md#build-the-usb-kit) · [Update an existing installation](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/docs/boards/rv1106/README.en.md#install-the-application)

For **RV1106 · Ultra W · eMMC · 720×720 screen · GT911 · MIS5001**. Flash the Luckfox system on Windows, then install Xiaotai over USB. **Flashing erases the board. Back up first. If Xiaotai is already installed, use the application update procedure.**

## 1. Prepare both files

| File | Source | Use |
| --- | --- | --- |
| `update.img` | Extract the [official image](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) ([Baidu mirror](https://pan.baidu.com/s/1Mhf5JMpkFuZo_TuaGSxBYg?pwd=2sf8), code `2sf8`). Select `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | Flash the bootloader, kernel, drivers and Buildroot system with SocToolKit |
| `xiaotai-ultra-w.zip` | On Linux with the prepared SDK, run `python3 tools/build_rv1106.py` at the Xiaotai repository root. Copy the ZIP from `port/linux/rv1106/dist/` to Windows | Extract it to run `install.cmd` |

Install the [Rockchip USB driver](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip) and restart Windows. Extract [SocToolKit](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip) and [Windows Platform-Tools](https://developer.android.com/tools/releases/platform-tools). Place the entire `platform-tools` folder beside `install.cmd`. Open PowerShell in that directory and run the online check.

```powershell
.\install.cmd check
```

Wait for **Package verified.** This downloads and verifies the audio configuration, CA bundle and license on the PC. Keep all files together. [Checksums](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/boards/luckfox/pico-ultra-w/download/README.md)

## 2. Flash the Luckfox system

1. With power off, attach the screen, touch ribbon, camera and antenna. Keep the board offline. Connect only one board to the PC.
2. Run SocToolKit as administrator and select **RV1106**. Hold **BOOT** while connecting the USB data port. Release the button once **MaskRom** or **Loader** appears.
3. Select **Firmware**, open the extracted `update.img` and click **Upgrade**. Leave power connected until the tool reports success. Close the tool and power up again with **BOOT released**. [Illustrated instructions](https://wiki.luckfox.com/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

If you flashed a custom image with Xiaotai already included, check touch and the home screen, then skip application installation.

## 3. Enable touch

In PowerShell, from the directory containing `install.cmd`, check the connection and open a board shell.

```powershell
.\platform-tools\adb.exe -d get-state
.\platform-tools\adb.exe -d shell
```

The first command should print `device`. On the board run `luckfox-config`, select **Compatible Devices → TouchScreen → enable** and choose the I²C address for your panel (`0x14` on the test unit). Save and reboot. [Luckfox touchscreen setup](https://wiki.luckfox.com/Luckfox-Pico-Ultra/RGB-Screen/)

## 4. Install and check Xiaotai

1. Wait for ADB to report `device` again. Double-click `install.cmd`, press **Y** and wait for **Success**. Power-cycle the board.
2. Swipe left from the face to the clock and right to return. Join 2.4 GHz Wi-Fi and follow the binding prompts. Tap the face to check the AI greeting, captions and volume.

The installer accepts only a fresh official 250607 system and verifies the board's runtime files before reusing them. The next boot disables factory SSH, Telnet, SMB, RTSP preview, test sound and the extra time service. USB debugging remains available.

**Troubleshooting**　For offline ADB, release BOOT, check the USB cable and port, and release the device from any VM. For an unresponsive screen, check touch settings and power down before reseating the ribbon. On failure, read the first error and `install.log` if present. Check Ultra **W**, eMMC and **250607**. Keep all verification enabled.
