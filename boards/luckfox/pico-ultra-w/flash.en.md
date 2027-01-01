<!-- SPDX-License-Identifier: MIT -->
# Flash and install on Luckfox Pico Ultra W

[中文](flash.md) · [English](flash.en.md)

This guide covers first installation. For builds and [existing device updates](../../../docs/boards/luckfox-pico-ultra-w/README.en.md#install-the-application), use the board guide for the same version.

For **RV1106 · Ultra W · eMMC · 720×720 screen · GT911 · MIS5001**. Flash the Luckfox system on Windows, then install XiaoTai over USB. **Flashing erases the board. Back up first. If XiaoTai is already installed, use the application update procedure.**

For an existing installation, use the complete `.tar` produced with `--package`. The USB kit’s `app.tar` is for first installation only. If system files fail verification, check the image version before proceeding. Updating the app does not require erasing the board.

## 1. Prepare both files

| File | Source | Use |
| --- | --- | --- |
| `update.img` | Extract the [official image](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing). Select `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | Flash the bootloader, kernel, drivers and Buildroot system with SocToolKit |
| `xiaotai-ultra-w.zip` | On Linux, [prepare the build environment](download/README.md#build-from-source), then run `python3 tools/build_rv1106.py`. Copy the ZIP from `port/linux/rv1106/dist/` to Windows | Extract it to run `install.cmd` |

| File | Bytes | SHA-256 |
|---|---:|---|
| [v3.0.0_luckfox-pico-ultra-w_usb.zip](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_luckfox-pico-ultra-w_usb.zip) | 3,738,050 | `eb532c591ec1bd8ee69d6694a5a0ea6435eb590942fda52df10ec7f12b33bd24` |

Choose either the release kit or the local `xiaotai-ultra-w.zip`. Neither includes a system image. Download [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt) to verify the release kit.

Before extraction, run `Get-FileHash -Algorithm SHA256` on the ZIP. For a release kit, compare the result with the SHA-256 listed for that exact filename in the checksum file. For a local kit, use the digest from that build. Stop on any mismatch.

Install the [Rockchip USB driver](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip) and restart Windows.

Extract [SocToolKit](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip) and [Windows Platform-Tools](https://developer.android.com/tools/releases/platform-tools).

Place the entire `platform-tools` folder beside `install.cmd`. Open PowerShell in that directory and run the online check.

```powershell
.\install.cmd check
```

Wait for **Package verified.** This downloads the audio configuration and checks the installation files against their SHA-256 digests.

Verify the following system files with `Get-FileHash` before flashing.

| File | SHA-256 |
|---|---|
| `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | `224c1b461e1e4d5cf683308952d191ad81fc207f6349cb0ccaeecc10eed2f992` |
| `update.img` | `62a0c5f1d4d60e39ff74bf9f0050cfadc74fbe337c74bff892467026b2abddce` |

## 2. Flash the Luckfox system

1. With power off, attach the screen, touch ribbon, camera and antenna. Keep the board offline. Connect only one board to the PC.
2. Run SocToolKit as administrator and select **RV1106**. Hold **BOOT** while connecting the USB data port. Release the button once **MaskRom** or **Loader** appears.
3. Select **Firmware**, open the extracted `update.img` and click **Upgrade**. Leave power connected until the tool reports success. Close the tool and power up again with **BOOT released**. [Illustrated instructions](https://wiki.luckfox.com/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

If you flashed a custom image with XiaoTai already included, check touch and the home screen, then skip application installation.

## 3. Enable touch

Open PowerShell beside `install.cmd`. Use Android Debug Bridge (ADB) to check the connection and open a board shell.

```powershell
.\platform-tools\adb.exe -d get-state
.\platform-tools\adb.exe -d shell
```

The first command should print `device`. On the board run `luckfox-config`, select **Compatible Devices → TouchScreen → enable** and choose the I²C address for your panel (`0x14` on the test unit). Save and reboot. [Luckfox touchscreen setup](https://wiki.luckfox.com/Luckfox-Pico-Ultra/RGB-Screen/)

## 4. Install and check XiaoTai

Check the board’s system trust store from the installation directory.

```powershell
.\platform-tools\adb.exe -d shell "test -s /etc/ssl/certs/ca-certificates.crt && echo CA-ready"
```

Continue when `CA-ready` appears. The stock 250607 image may lack this file. If missing, ask the system maintainer to provision an approved PEM bundle of CA certificates at the path above, owned by root with mode `0644` and no private keys. The installer only reads the system file and stops if it is missing.

1. Wait for ADB to report `device` again. Double-click `install.cmd`, press **Y** and wait for **Success**. Power-cycle the board. For the release kit, verify version `3.0.0`.
2. Swipe left from the face to the clock and right to return. Join 2.4 GHz Wi-Fi and follow the binding prompts. Tap the face to check the AI greeting, captions and volume.

The installer accepts only a fresh official 250607 system and verifies the board's runtime files before reusing them. The next boot disables factory SSH, Telnet, SMB, RTSP preview, test sound and the extra time service. USB debugging remains available.

**Troubleshooting**　For offline ADB, release BOOT, check the USB cable and port, and release the device from any VM. For an unresponsive screen, check touch settings and power down before reseating the ribbon.

On failure, read the first error and `install.log` if present. Check Ultra **W**, eMMC and **250607**. Keep all verification enabled.
