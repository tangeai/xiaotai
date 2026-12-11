# 在板上安装和升级应用

以下命令用于 **正常启动** 的 Luckfox Pico Ultra W。新板先[烧录匹配的 Buildroot 系统](flash.md)。修改应用后，只需通过 USB ADB 安装新的应用包。整个操作不进入 BOOT 烧录模式，不写 eMMC 引导分区。

以下统一使用版本名 `customer-001`。如果选了其他版本号，请同时替换文件名、临时目录和解包后的目录名。第一次安装和后续升级都使用相同的板端安装器。

## 1. 准备普通 tar 应用包

按[编译与打包](build.md)在 Ubuntu 生成 `dist/customer-001.tar`。将这个**普通 tar 文件**复制到运行 ADB 的电脑；下文假设当前目录有 `dist/customer-001.tar`。参考板 BusyBox 的 `tar` 没有 gzip 解压选项，使用工具生成的普通 `.tar`。不需要在 Windows 预先解包，板端解包能保留 Unix 权限和程序别名。

升级已在用的板子时，先结束 AI、微信、设备通话和房间讲话，再开始安装。向多块设备量产前，先选一块板验证。下例假设只有这块板连接 ADB；连接多块时应在每条 ADB 命令的 `adb` 后加上 `-s <目标序列号>`。

## 2. 检查连接、空间和版本

在**电脑**运行：

```sh
adb devices
adb shell id -u
adb shell df -k /tmp /userdata
adb shell ls -ldn /etc/init.d /run /userdata /usr/share/udhcpc/default.script.d
```

确认 `adb devices` 显示 `device`、`id -u` 输出 `0`。如果已有应用，还可用下面两行查看当前和上一版本：

```sh
adb shell readlink /userdata/luckfox-tirtc/current
adb shell readlink /userdata/luckfox-tirtc/previous
```

首次安装可以没有这两个链接。安装器在 `/userdata/luckfox-tirtc/releases/` 按版本保存文件；同名版本已存在时会拒绝覆盖。打包时使用新的版本号。

检查 `df -k` 的可用列（KiB）。临时目录需要**普通 tar 与解包目录之和**，`/userdata` 还需要一份完整的新版本及少量额外空间。通常可用普通 tar 的文件大小分别估算为约两份和一份，再预留余量。如果两处实际在同一个文件系统上，可用空间要同时满足两项。空间紧张时先备份并核对旧版本，保留当前版和可用的回退版，勿直接覆盖正在运行的可执行文件。使用内存文件系统的 `/tmp` 还要为正在运行的应用留出可用内存。

## 3. 上传并校验应用包

在**运行 ADB 的电脑**上执行，当前目录下应能找到 `dist/customer-001.tar`。临时目录由 root 创建，本示例要求该目录尚不存在，以免误用旧包。若 `mkdir` 失败，先检查原因再继续：

```sh
adb shell mkdir -m 700 /tmp/install-customer-001
adb push dist/customer-001.tar /tmp/install-customer-001/app.tar
adb shell sha256sum /tmp/install-customer-001/app.tar
```

将板端结果与自己打包时输出的 `board_tar_sha256` 或发布方提供的普通 tar 校验值核对。电脑本地也可运行 Windows 的 `Get-FileHash .\dist\customer-001.tar -Algorithm SHA256` 或 Ubuntu 的 `sha256sum dist/customer-001.tar`。两端校验一致后再解包。

## 4. 安装、启动并读取结果

在电脑输入 `adb shell`，以下命令在**开发板**执行：

```sh
cd /tmp/install-customer-001 &&
tar -xf app.tar &&
sh customer-001/scripts/install-on-board.sh /tmp/install-customer-001/customer-001
```

看到 `Installed customer-001` 后继续。首次安装需要显式启动。升级前服务若在运行，安装器会等待新应用响应本地状态检查，检查超时则恢复上一版。设备暂时离线也能通过本地检查。下面的 `start` 在服务已运行时可重复执行：

```sh
/etc/init.d/S95luckfox-tirtc start
cat /userdata/luckfox-tirtc/current/RELEASE
/etc/init.d/S95luckfox-tirtc status
tail -n 50 /userdata/tirtc/logs/current.log
```

版本应为 `customer-001`，`status` 应显示 supervisor 和应用状态。用 `tail -f /userdata/tirtc/logs/current.log` 可持续观察，按 Ctrl+C 返回。启动后在屏幕设置 Wi-Fi，按设备提示完成绑定，然后至少体验一项本次修改涉及的功能。进程在运行只能确认本地启动，云服务上线还需要正确的系统时间、网络和账户绑定。界面与功能入口见[功能说明](features.md)。

检查微信视频时，分别确认手机能看到设备画面、设备能看到手机画面，并在挂断后确认开发板回到首页。快速移动手机时，设备端画面可能卡顿。反馈问题时请记录应用版本、通话时间和卡顿发生在哪一端。分享对应时段的日志前，请遮盖联系人 OpenID、设备和房间标识以及连接凭据。

确认安装和体验符合预期后，可以回收本次上传的临时文件。若下次正常重启会清空 `/tmp`，也可由系统清理。本例仅针对本次新建的固定临时目录：

```sh
cd / &&
test "$(cat /userdata/luckfox-tirtc/current/RELEASE)" = customer-001 &&
rm -f /tmp/install-customer-001/app.tar &&
rm -rf /tmp/install-customer-001/customer-001 &&
rmdir /tmp/install-customer-001
```

## 5. 下次调试自己的代码

1. 在 Ubuntu 修改并编译业务，选择新版本名（例如 `customer-002`），生成配套 tar。
2. 按上面的第 2 至 4 步替换版本号并安装。UI、音频和通信相关库一起随包更新，设备的绑定和设置单独存储。设备凭据只属于这块板。
3. 在板端用 `readlink /userdata/luckfox-tirtc/current` 检查实际启动版本。调用 `/etc/init.d/S95luckfox-tirtc restart` 可重新启动当前服务；该操作会中断正在进行的业务。

应用包面向本工程的程序接口。安装器会运行 `luckfox-tirtc --help` 和 `--check-config`。基于本工程开发时保留这些入口和 supervisor 启动契约。要运行一个完全独立的交叉编译程序，可先给它单独的名字放到 `/tmp`，用自己的启动参数在 shell 运行。

## 6. 安装失败和恢复

| 现象 | 处理 |
| --- | --- |
| 上传前 ADB 列表为空 | 检查板子是否正常启动、数据线、主机 USB 归属。Windows 烧录工具中的 MaskRom/Loader 与应用安装使用的 ADB 是两个模式 |
| `Release already exists` | 核对 `current`、`previous` 和待安装包。要部署已修改的构建，使用新版本号重新打包 |
| `DHCP hook directory unavailable` 或 `Unsafe installation parent` | 核对系统目录是否存在，属主 UID 是否为 0，以及组和其他用户是否无写权限。自编译镜像请按[系统检查](flash.md#4-正常启动并核对系统)核对打包权限 |
| 安装预检提示无法读取 `wlan0` 的 MAC | 在板端执行 `ip link show wlan0`。若接口缺失，检查 Wi-Fi 模组、系统镜像和驱动，确认 `/sys/class/net/wlan0/address` 可读后再安装 |
| `Unsafe package`、校验失败、无法运行新程序 | 重新核对普通 tar 的 SHA-256 和来源，确认使用本文的 root 解包步骤、匹配的 SDK/ABI 和配套库。在 Windows 解压再逐文件上传易丢失权限和符号链接 |
| `No space left on device` | 查看 `df -k /tmp /userdata`，确认问题出现在上传、解包还是复制版本阶段。先保留失败记录和能启动的版本 |
| 安装中途报错 | 安装器会尝试恢复原 `current`、启动脚本、DHCP hook 和原服务状态。检查 `/userdata/luckfox-tirtc/install-failed-*.txt`、`current` 和服务日志；记录中只有进入安装事务后的失败才会生成 |
| 新版本已安装但业务异常 | 查看 `previous` 找到原版本号。常用恢复方式是用保留的上一版源码和依赖以**新的发布编号**重建完整包，再按正常升级流程安装。安装器没有“仅切换链接”的完整回滚命令；只改 `current` 会遗漏版本对应的启动脚本和 DHCP hook |

目前的安装器在运行时校验每个文件并保持原版本，可以从常规安装错误中恢复；掉电或强制杀死安装器后，应先核对实际链接、服务状态和失败记录，再决定重试或恢复。相关命令与检查项以[安装脚本](../scripts/install-on-board.sh)和[启动脚本](../scripts/S95luckfox-tirtc)为准。
