<!-- SPDX-License-Identifier: MIT -->
# 幸狐 Pico Ultra W 烧录与安装（Windows）

[中文](flash.md) · [English](flash.en.md)

仅适用于 **RV1106 · Ultra W · eMMC**，配 720×720 屏、GT911 触摸和 MIS5001 摄像头。新板先刷幸狐系统，再装小钛。**整机烧录会清空板上数据，请先备份。** 已有小钛的设备请按板卡指南升级应用。

## 1. 下载

- [幸狐官方系统](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing) · [百度网盘备用入口](https://pan.baidu.com/s/1Mhf5JMpkFuZo_TuaGSxBYg?pwd=2sf8)（提取码 `2sf8`）。选 Buildroot 的 `Luckfox_Pico_Ultra_W_EMMC_250607.zip`，保留 W 和版本号。[官网说明](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/overview/)
- [瑞芯微 USB 驱动](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip) · [SocToolKit 烧录工具](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip) · [Windows Platform-Tools（ADB）](https://developer.android.com/tools/releases/platform-tools) · [小钛测试应用](https://github.com/tangeai/xiaotai/raw/refs/heads/feat/rv1106-smart-terminal/boards/luckfox/pico-ultra-w/download/xiaotai-3.0.0-dev-r9b.zip)

## 2. 烧录整机

1. 安装 USB 驱动，重启电脑。解压系统包和烧录工具。断电接好屏幕、触摸排线、摄像头和天线，先不要联网。
2. 以管理员身份打开 SocToolKit，选 **RV1106**。按住板上 **BOOT** 接入 USB 数据线，识别到 **MaskRom** 或 **Loader** 后松开。
3. 点 **Firmware** 选解压出的 `update.img`，点 **Upgrade**，等成功后正常开机。期间保持供电。[幸狐操作图解](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

这个镜像含引导程序、U-Boot、内核、驱动和文件系统，不用分区单刷。如果用的是已集成小钛的自制 `update.img`，开机后可直接检查界面。

## 3. 安装小钛

1. 电脑保持联网。解压小钛应用，将解压后的 `platform-tools` 文件夹放在 `install.cmd` 旁。只连接这一块板，正常启动，**不用按 BOOT**。
2. 双击 `install.cmd`，按 **Y** 确认。看到 **Success** 后重新上电。进入小钛首页，连接 2.4 GHz Wi-Fi，按提示绑定，左右滑动并试一次 AI 对话。

安装器只接收全新的官方 250607 系统，从上游下载并校验音频配置、CA 证书集和许可，复用板上驱动库。下次开机停用原厂 SSH、Telnet、SMB、RTSP 预览和测试音，保留 USB 调试，使用系统校时。

**常见问题**　识别不到板子，先检查驱动、数据线和虚拟机 USB 占用。画面正常但不能触摸时，断电检查排线，再按[触摸配置](https://wiki.luckfox.com/zh/Luckfox-Pico-Ultra/RGB-Screen/)用 `luckfox-config` 启用 TouchScreen，本样机地址为 `0x14`。
