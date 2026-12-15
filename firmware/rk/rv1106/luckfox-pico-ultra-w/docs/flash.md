# Luckfox Pico Ultra W 首次烧录

本页适用于 **Luckfox Pico Ultra W / RV1106 / eMMC / Buildroot**。首次安装分两步：先用 USB 把 Linux 基础镜像刷入 eMMC，再在正常启动的 Linux 上安装 TiRTC 应用包。已有匹配系统的板子直接从[应用部署](deploy.md)开始。

| 准备项 | 用途 |
| --- | --- |
| 一块 Ultra W、一根可传数据的 USB Type-C 线、稳定电源 | USB 连接烧录主机。进入烧录模式时，只连接目标板 |
| 对应板型的完整系统镜像 `update.img` | 由匹配的幸狐 SDK 构建，通常位于 SDK 的 `output/image/`。本源码仓库不随附预装 TiRTC 的整机镜像 |
| Windows 上的 DriverAssistant、SocToolKit，或 Ubuntu 22.04 x86_64 上的 `upgrade_tool` | 下载入口见[幸狐官方镜像与驱动](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/overview/)及[eMMC 烧录图解](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/) |
| 适用于该固件的应用包 `<版本>.tar` | 应用开发者按[构建说明](build.md)生成；它会在 Linux 启动后安装 |

### 1. 选择镜像并核对板型

使用构建应用时配套的 **Ultra eMMC IPC Buildroot** 系统。参考板使用 ARMv7 hard-float、uClibc 和 MIS5001 摄像头。自行从 SDK 构建系统时采用板级配置 `BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk`；提交版本和依赖见[构建说明](build.md)。选择官方预编译镜像时，也要核对板型、传感器支持和媒体库版本。

整包烧录可能重写用户分区。已投入使用的设备应先备份本机需要保留的设置与身份，保持凭据私有。客户的出厂镜像应从干净的构建输入制作，各台设备首次上线后分别绑定。核对镜像发布方提供的 SHA-256 后再写入。Windows 可执行：

```powershell
Get-FileHash .\update.img -Algorithm SHA256
```

### 2. Windows 全量烧录

1. 安装官方 DriverAssistant 中的驱动，按安装提示重启电脑。用管理员身份启动 SocToolKit，选择芯片 **RV1106**。
2. 断开开发板全部供电，按住板上的 **BOOT**，用 USB 数据线接回电脑。看到 SocToolKit 显示 **MaskRom** 或 **Loader** 后松开按键。若电脑同时开着虚拟机，选择把 USB 设备连接到 Windows 主机。
3. 点 **Firmware**，选择上一步的完整 `update.img`，再点 **Upgrade**。正常全量刷机一次即可，不必另做分区下载或先擦除。
4. 保持供电，等工具报告升级成功后让板子正常启动。手动重新上电时松开 BOOT。只看到 `RK3xxx` 或 `MaskRom` 表示电脑识别到了烧录设备，此时还不能用 ADB 登录。

工具按钮和驱动识别示意见[幸狐 Ultra 系列官方操作图解](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)。

### 3. 使用 Ubuntu 烧录时

这是第 2 步的另一种主机选择。将 USB 设备连接到 Ubuntu 22.04 x86_64，按官方图解安装 `upgrade_tool`。按住 BOOT 插线后，在含 `update.img` 的目录执行：

```sh
sudo upgrade_tool uf update.img
```

成功日志以 `Upgrade firmware ok.` 结束。按官方 SDK 的一键流程时，把镜像放入 SDK 的 `output/image/update.img`，在 SDK 根目录执行 `sudo ./rkflash.sh update`，二选一即可。[Linux 烧录说明](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/Getting-Started/eMMC-Models/)

### 4. 正常启动并核对系统

将 USB 接到运行 ADB 的主机，使用 [Android SDK Platform-Tools](https://developer.android.com/tools/releases/platform-tools)。下面前四行在电脑终端执行：

```sh
adb devices
adb shell id -u
adb shell uname -m
adb shell cat /proc/device-tree/model
```

应观察到一个状态为 `device` 的目标、用户 ID 为 `0` 和 ARMv7 系统。参考镜像的型号字符串可能显示 Ultra；按实物板型核对。若 ADB 没有设备而 SocToolKit 仍显示 Loader/MaskRom，松开 BOOT 后正常重启。没有开启 ADB 的定制镜像可用自己的 SSH 或串口控制台完成板端步骤。

在电脑输入 `adb shell`，以下在板端查看：

```sh
df -k /tmp /userdata
ls -ldn /etc/init.d /run /userdata /usr/share/udhcpc/default.script.d
ip link show wlan0
ls -l /dev/fb0 /dev/input
cat /proc/asound/cards
date -u
```

安装前确认上述四个系统目录均存在、可写且由 root（UID 0）拥有，组和其他用户无写权限，目录本身不能是符号链接。自编译镜像若带入编译主机的 UID，应比对同次 Buildroot 生成的 `rootfs.tar`，在镜像打包阶段恢复正确的文件属主和权限。首次安装前，先在基础系统上分别确认屏幕、触摸和摄像头。

#### 4.1 点亮 LF40-720720-ARK 并启用触摸

1. **断开整板供电后接线。** 将 4 寸屏通过配套转接板接到 Ultra W 的 RGB 接口，锁紧排线后再上电。官方屏幕教程列出的网盘镜像默认使用 720 × 720，GT911 触摸默认关闭。自编译镜像按下面的读数逐项确认。[幸狐 Ultra RGB 屏幕接线、分辨率与触摸设置](https://wiki.luckfox.com/zh/Luckfox-Pico-Ultra/RGB-Screen/)
2. **确认显示设备。** 在板端执行下面三条命令。参考板依次读到 `rockchipdrmfb`、`720,720` 和 `32`。第二项是虚拟帧缓冲大小，使用多缓冲的镜像可高于屏幕的可见高度。若没有 `/dev/fb0` 或图像未按 720 × 720 显示，先核对 Ultra 板级镜像和 RGB 屏幕配置。

   ```sh
   cat /sys/class/graphics/fb0/name
   cat /sys/class/graphics/fb0/virtual_size
   cat /sys/class/graphics/fb0/bits_per_pixel
   ```

3. **启用 GT911。** 在板端执行 `cat /proc/bus/input/devices`。如果已有名为 `Goodix Capacitive TouchScreen` 的输入设备和对应的 `eventN`，进入下一步。否则运行 `luckfox-config`，依次选择 **Compatible Devices → TouchScreen → enable**，按转接板实际配置选择 I²C 地址（官方示例通常为 `0x14`）。若工具提示 I2C3 或相应引脚已被其他外设占用，先确认冲突配置的用途，仅释放确定闲置的引脚。保存配置，运行 `reboot`，待系统正常启动后重新检查输入设备。事件编号可能随镜像变化，应用会按设备名称查找。
4. **验收。** 安装应用后，检查首页文字、颜色和显示方向，确认屏幕四角触摸位置与指尖一致，再点击“⋯ → 设备设置”并返回。

#### 4.2 确认 MIS5001 能实际出图

1. 断电后打开 CSI 插座的黑色卡扣，将摄像头排线的**金属触点朝向 RV1106 芯片**，插到底、锁紧后再上电。幸狐的 Ultra 摄像头流程针对 **Buildroot**。[幸狐 Ultra CSI 摄像头接线和实时预览](https://wiki.luckfox.com/zh/Luckfox-Pico-Ultra/CSI-Camera/)
2. 在板端执行 `cat /sys/class/video4linux/v4l-subdev*/name`，查找包含 `mis5001` 的传感器名称。参考板可见 `m00_b_mis5001`，其后的总线地址以实际输出为准。匹配的 Ultra IPC 配置会随系统加载传感器驱动和相应的 ISP 参数。
3. **在安装 TiRTC 前验收画面。** 使用仍运行原厂 RKIPC 服务的基础系统时，让电脑连通开发板，在 VLC 的“打开网络串流”中输入 `rtsp://<开发板实际 IP>/live/0`。移动镜头前的物体，确认画面持续更新。若未识别传感器，先核对板型、驱动和排线；若已识别但没有画面，再检查 RKIPC 服务和网络。安装本项目后，通过[小钛实时查看](features.md)验证应用摄像头通路。

#### 4.3 关闭原厂镜像的开机喇叭测试音（可选）

部分幸狐镜像会在开机时由 `/oem/usr/bin/RkLunch.sh` 调用 `rk_mpi_ao_test` 播放 `/oem/usr/share/speaker_test.wav`。原厂音量键也可能使用这份 WAV，请将它保留在原路径。如果以前已将其改名为 `speaker_test.wav.disabled`，先在板端以 root 恢复文件：

```sh
sound=/oem/usr/share/speaker_test.wav
if [ ! -e "$sound" ] && [ ! -L "$sound" ] && [ -f "$sound.disabled" ] && [ ! -L "$sound.disabled" ]; then
    mv "$sound.disabled" "$sound" && sync
fi
```

按[应用安装步骤](deploy.md)安装新版应用后，如需静音开机，在开发板以 root 运行：

```sh
sh /userdata/luckfox-tirtc/current/scripts/disable-factory-boot-sound.sh
```

工具核对原厂脚本的测试音命令，通过语法检查后替换启动脚本，只停用这一条播放命令，下次开机生效。脚本版本不匹配时请保留原状，核对所用镜像的启动流程。若需恢复，运行以下命令。重新烧录整机镜像后，应重新检查开机音设置。[工具源码](../scripts/disable-factory-boot-sound.sh)

```sh
sh /userdata/luckfox-tirtc/current/scripts/disable-factory-boot-sound.sh --restore
```

### 5. 基线系统的网络和校时设置

首次刷入原厂系统或自行构建系统后，先通过 USB 登录检查。产品固件若已集成这些设置，核对即可。以下处理适用于参考 Buildroot 镜像；采用其他网络服务时，按照实际系统的接口所有者配置。

| 需要达到的状态 | 板上核对和设置 |
| --- | --- |
| 一个程序负责一个接口的 DHCP | 查看 `grep -n '^denyinterfaces' /etc/dhcpcd.conf` 和 `ps`。参考镜像由 WLAN 的 `udhcpc` 负责租约，USB 网卡使用镜像的静态配置。若独立的 `dhcpcd` 也会接管这两个接口，先用 `cp -p` 备份该文件，再编辑已有 `denyinterfaces` 设置，让有效配置包含 `wlan0 usb0`，同时保留原本需要排除的其他接口 |
| 一个校时服务维护正确的 UTC | 查看 `pidof ntpd`、`date -u` 和 `sed -n '/^\[network\.ntp\]/,/^\[/p' /oem/usr/share/rkipc-mis5001-500w.ini`。参考镜像采用系统 `ntpd`，如果 RKIPC 也在周期校时，先备份该 INI 文件，再仅将 `[network.ntp]` 段的 `enable` 改为 `0`。以网络已通、系统 UTC 正确且持续稳定为验收条件 |
| 本地显示中国标准时间 | 参考配置的 `/etc/TZ` 内容为 `CST-8`。用 `cat /etc/TZ` 检查；面向其他地区开发时，系统时区和应用启动脚本中的 `TZ` 应一致。时区用于显示，系统 UTC 应保持正确 |

变更前保留同一设备的配置副本，刷机或恢复时不要把 Wi-Fi 配置、凭据、密钥文件复制到客户公共镜像。重启后，通过 USB 重新检查上述设置。至此基础系统已就绪，下一步是[编译 TiRTC 应用](build.md)或[安装已有应用包](deploy.md)。
