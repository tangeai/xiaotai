<!-- SPDX-License-Identifier: MIT -->
# 幸狐 Pico Ultra W 烧录与安装

[中文](flash.md) · [English](flash.en.md) · [从源码编译](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/docs/boards/rv1106/README.md#从源码生成安装包) · [已有小钛，更新应用](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/docs/boards/rv1106/README.md#烧录与应用安装)

适用 **RV1106 · Ultra W · eMMC · 720×720 屏 · GT911 · MIS5001**。新板分两次操作，先在 Windows 烧录幸狐系统，再用 USB 安装小钛。**整机烧录会清空板上数据，请先备份。已有小钛的设备不要重刷或使用首次安装器。**

## 1. 准备两个文件

| 文件 | 获取方式 | 用途 |
| --- | --- | --- |
| `update.img` | 解压[幸狐官方底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing)（[百度网盘](https://pan.baidu.com/s/1Mhf5JMpkFuZo_TuaGSxBYg?pwd=2sf8)，提取码 `2sf8`）。确认文件名为 `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | 交给 SocToolKit，包含引导、内核、驱动和 Buildroot 系统 |
| `xiaotai-ultra-w.zip` | 在已准备好 SDK 的 Linux 主机上，从小钛仓库根目录运行 `python3 tools/build_rv1106.py`。将 `port/linux/rv1106/dist/` 下的 ZIP 复制到 Windows | 解压后运行 `install.cmd` |

电脑需安装[瑞芯微 USB 驱动](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip)，重启后解压 [SocToolKit](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip) 和 [Windows Platform-Tools](https://developer.android.com/tools/releases/platform-tools)。将整个 `platform-tools` 文件夹放到 `install.cmd` 旁边。在该目录打开 PowerShell，运行以下联网检查。

```powershell
.\install.cmd check
```

看到 **Package verified.** 再接板。这一步只在电脑上获取并校验音频配置、CA 证书集和许可。保留整个目录。[文件校验](https://github.com/tangeai/xiaotai/blob/feat/rv1106-smart-terminal/boards/luckfox/pico-ultra-w/download/README.md)

## 2. 烧录幸狐系统

1. 断电接好显示屏、触摸排线、摄像头和天线。先不要让板子联网。Windows 只接这一块板。
2. 以管理员身份打开 SocToolKit，选 **RV1106**。按住板上 **BOOT**，通过 USB 数据口连接电脑。显示 **MaskRom** 或 **Loader** 后松开。
3. 点 **Firmware**，选幸狐的 `update.img`，点 **Upgrade**。保持供电，等待成功提示。关闭工具，重新上电，**不按 BOOT**。[幸狐操作图解](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

若刚刷入的是自行制作且已集成小钛的整机镜像，确认触摸后直接检查首页，跳过应用安装。

## 3. 启用触摸

在 `install.cmd` 所在目录的 PowerShell 里检查连接并进入板端。

```powershell
.\platform-tools\adb.exe -d get-state
.\platform-tools\adb.exe -d shell
```

第一条应显示 `device`。进入板端后运行 `luckfox-config`，选择 **Compatible Devices → TouchScreen → enable**，根据屏幕选择 I²C 地址（本样机为 `0x14`）。保存并重启。[幸狐触摸配置](https://wiki.luckfox.com/zh/Luckfox-Pico-Ultra/RGB-Screen/)

## 4. 安装并检查小钛

1. 等待正常开机，再确认 ADB 显示 `device`。双击 `install.cmd`，按 **Y**。出现 **Success** 后重新上电。
2. 在表情首页左滑到时钟，右滑返回。连接 2.4 GHz Wi-Fi，按提示绑定。点表情发起一次 AI 对话，检查首句、字幕和音量。

安装器只接受全新的官方 250607 系统，核对原厂文件后复用板上运行库。下次启动停用原厂 SSH、Telnet、SMB、RTSP 预览、测试音和重复的校时服务，保留 USB 调试。

**遇到问题**　ADB 离线时确认已松开 BOOT，换数据线或 USB 口，检查虚拟机是否占用设备。屏亮但不能触摸时，先核对触摸配置，再断电检查排线。校验或安装失败时查看首条报错及 `install.log`（如有），核对 Ultra **W**、eMMC 和 **250607** 版本，勿跳过校验。
