<!-- SPDX-License-Identifier: MIT -->
# 幸狐 Pico Ultra W 烧录与安装

[中文](flash.md) · [English](flash.en.md)

本页用于首次安装。源码编译与[已有设备的更新](../../../docs/boards/luckfox-pico-ultra-w/README.md#烧录与应用安装)请查同版本板卡指南。

适用 **RV1106 · Ultra W · eMMC · 720×720 屏 · GT911 · MIS5001**。新板分两次操作，先在 Windows 烧录幸狐系统，再用 USB 安装小钛。**整机烧录会清空板上数据，请先备份。已有小钛的设备不要重刷或使用首次安装器。**

已有小钛的板子请用 `--package` 生成的完整 `.tar` 更新。USB 包里的 `app.tar` 仅供首次安装。系统文件校验失败时先核对底包版本，无需为应用更新擦除设备。

## 1. 准备两个文件

| 文件 | 获取方式 | 用途 |
| --- | --- | --- |
| `update.img` | 解压[幸狐官方底包](https://drive.google.com/file/d/1Wo6tgt87K7lm7Wf-PU910qxi_0KgFcHN/view?usp=sharing)。确认文件名为 `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | 交给 SocToolKit，包含引导、内核、驱动和 Buildroot 系统 |
| `xiaotai-ultra-w.zip` | 在 Linux 上[准备构建环境](download/README.md#从源码编译)，运行 `python3 tools/build_rv1106.py`。将 `port/linux/rv1106/dist/` 下的 ZIP 复制到 Windows | 解压后运行 `install.cmd` |

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_luckfox-pico-ultra-w_usb.zip](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_luckfox-pico-ultra-w_usb.zip) | 3,738,050 | `eb532c591ec1bd8ee69d6694a5a0ea6435eb590942fda52df10ec7f12b33bd24` |

正式版首装包与本地构建的 `xiaotai-ultra-w.zip` 任选其一，均不含整机镜像。下载[v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt) 核对正式版。

解压前用 `Get-FileHash -Algorithm SHA256` 计算 ZIP 的摘要。下载的首装包请对照同页校验清单中对应文件名的 SHA-256，本地包请对照本次构建的摘要。校验不符时停止。

电脑需安装[瑞芯微 USB 驱动](https://github.com/LuckfoxTECH/luckfox-aura-docs/releases/download/v0.0.1/DriverAssitant_v5.13.zip)，重启后解压 [SocToolKit](https://files.luckfox.com/wiki/Luckfox-Pico/Software/SocToolKit_v1.98_20240705_01_win.zip)。

再下载并解压 [Windows Platform-Tools](https://developer.android.com/tools/releases/platform-tools)。

将整个 `platform-tools` 文件夹放到 `install.cmd` 旁边。在该目录打开 PowerShell，运行以下联网检查。

```powershell
.\install.cmd check
```

看到 **Package verified.** 再接板。这一步下载音频配置并校验安装文件的 SHA-256。

烧录前用 `Get-FileHash` 核对以下系统文件的 SHA-256。

| 文件 | SHA-256 |
|---|---|
| `Luckfox_Pico_Ultra_W_EMMC_250607.zip` | `224c1b461e1e4d5cf683308952d191ad81fc207f6349cb0ccaeecc10eed2f992` |
| `update.img` | `62a0c5f1d4d60e39ff74bf9f0050cfadc74fbe337c74bff892467026b2abddce` |

## 2. 烧录幸狐系统

1. 断电接好显示屏、触摸排线、摄像头和天线。先不要让板子联网。Windows 只接这一块板。
2. 以管理员身份打开 SocToolKit，选 **RV1106**。按住板上 **BOOT**，通过 USB 数据口连接电脑。显示 **MaskRom** 或 **Loader** 后松开。
3. 点 **Firmware**，选幸狐的 `update.img`，点 **Upgrade**。保持供电，等待成功提示。关闭工具，重新上电，**不按 BOOT**。[幸狐操作图解](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

若刚刷入的是自行制作且已集成小钛的整机镜像，确认触摸后直接检查首页，跳过应用安装。

## 3. 启用触摸

在 `install.cmd` 所在目录打开 PowerShell，通过 ADB（安卓调试桥）检查连接并进入板端。

```powershell
.\platform-tools\adb.exe -d get-state
.\platform-tools\adb.exe -d shell
```

第一条应显示 `device`。进入板端后运行 `luckfox-config`，选择 **Compatible Devices → TouchScreen → enable**，根据屏幕选择 I²C 地址（本样机为 `0x14`）。保存并重启。[幸狐触摸配置](https://wiki.luckfox.com/zh/Luckfox-Pico-Ultra/RGB-Screen/)

## 4. 安装并检查小钛

先确认板端系统已配置根证书。在安装目录运行以下命令。

```powershell
.\platform-tools\adb.exe -d shell "test -s /etc/ssl/certs/ca-certificates.crt && echo CA-ready"
```

看到 `CA-ready` 后继续。原版 250607 可能没有这个文件。若缺少，请先由系统维护者将审核过的 PEM 格式 CA 证书集配置到上述路径。文件须归 root 所有，权限为 `0644`，不能含私钥。安装程序只读取已有证书，缺失时会停止。

1. 等待正常开机，再确认 ADB 显示 `device`。双击 `install.cmd`，按 **Y**。出现 **Success** 后重新上电。使用正式版时核对版本 `3.0.0`。
2. 在表情首页左滑到时钟，右滑返回。连接 2.4 GHz Wi-Fi，按提示绑定。点表情发起一次 AI 对话，检查首句、字幕和音量。

安装器只接受全新的官方 250607 系统，核对原厂文件后复用板上运行库。下次启动停用原厂 SSH、Telnet、SMB、RTSP 预览、测试音和重复的校时服务，保留 USB 调试。

**遇到问题**　ADB 离线时确认已松开 BOOT，换数据线或 USB 口，检查虚拟机是否占用设备。屏亮但不能触摸时，先核对触摸配置，再断电检查排线。

校验或安装失败时查看首条报错及 `install.log`（如有），核对 Ultra **W**、eMMC 和 **250607** 版本，勿跳过校验。
