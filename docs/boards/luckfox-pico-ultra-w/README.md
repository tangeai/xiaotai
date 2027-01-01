# 幸狐 Luckfox Pico Ultra W · RV1106

[中文](README.md) · [English](README.en.md) · [分层与设备接入](architecture.md)

把 eMMC 版 Pico Ultra W 接上 720×720 触摸屏和 MIS5001 摄像头，就可以搭建一台 Linux 音视频终端。点一下屏幕上的表情开始 AI 语音对话，打开通讯录可以呼叫其他设备或发起微信音视频通话。多人对讲支持按住说话，绑定后的用户也可以从网页实时查看画面和对讲。

<img src="../../../docs/images/boards/luckfox-pico-ultra-w.webp" alt="幸狐 Pico Ultra W 实物，连接 MIS5001 摄像头、天线和显示表情首页的方形触摸屏" width="300">

板卡 ID 为 [`luckfox-pico-ultra-w`](../../../boards/luckfox/pico-ultra-w/board.json)，默认产品为 [`companion`](../../../products/companion/product.json)。仅适用于 Ultra W eMMC、原厂 Buildroot 250607、720×720 触摸屏和 MIS5001。整机烧录会清空数据，先备份。

## 烧录与应用安装

| 文件 | 字节数 | SHA-256 |
|---|---:|---|
| [v3.0.0_luckfox-pico-ultra-w_usb.zip](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_luckfox-pico-ultra-w_usb.zip) | 3,738,050 | `eb532c591ec1bd8ee69d6694a5a0ea6435eb590942fda52df10ec7f12b33bd24` |

解压前请对照校验清单 [v3.0.0_SHA256SUMS.txt](https://github.com/tangeai/xiaotai/releases/download/v3.0.0/v3.0.0_SHA256SUMS.txt)，不符时停止。

- **首次安装**。下载 [v3.0.0 正式版](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0) `v3.0.0_luckfox-pico-ultra-w_usb.zip` 或使用[本地生成的 ZIP](#从源码生成安装包)。公开包按同页 SHA-256 核验，失败时停止。它只含应用及配套安装文件，没有整机镜像或固定烧录偏移。
- **Windows 安装**。按[烧录与安装指南](../../../boards/luckfox/pico-ultra-w/flash.md)解压，联网执行 `.\install.cmd check`，确认 `Package verified.`。准备原厂系统，启用触摸，确认 ADB 调试连接与系统根证书可用后再运行安装器。看到 `Success` 后重启并核对运行期版本 `3.0.0`，转到[首次使用](#首次使用)。
- **自制整机镜像**。先[编译应用](#编译)，再[制作整机固件](#制作整机固件)，将小钛集成到 `update.img` 中。整机烧录会覆盖用户分区。
- **更新已有小钛**。在目标版本源码中按[编译](#编译)用 `--package` 生成完整的 `<标签>.tar`。此包包含所需的运行库，保留原有分区、内核、驱动和图像参数。USB 首装包里的 `app.tar` 需要从全新 250607 系统补齐原厂库，不能单独升级。

安装前记录 `readlink /userdata/luckfox-tirtc/current`，备份当前应用包、启动脚本、DHCP 钩子和私有状态目录。
保留原权限，禁止把身份、配网数据或完整日志加入工单和版本库。

先在电脑上核对交付记录中的归档 SHA-256，把未压缩的 `.tar` 传到板上受控目录。以下命令在板端以 root 运行。
示例标签为 `xt3-local`，请与归档内的实际标签一致。同名版本不会覆盖。

空间紧张时，把归档和解包目录放在另一块受控文件系统上。先确认目标分区有空间同时保留现用程序、新应用和回退文件。下面的第一条脚本命令只读核验包和空间。输出的需求量是下限，还需预留文件系统开销和运行数据空间。空间不足时停止，保留可用版本和用户数据。

```sh
set -eu
label=xt3-local
work=$(mktemp -d /userdata/xt-install.XXXXXX)
tar xf "/userdata/$label.tar" -C "$work"
(cd "$work/$label" && sha256sum -c SHA256SUMS)
sh "$work/$label/scripts/install-on-board.sh" --check-space "$work/$label"
# 空间检查通过并预留运行空间后再安装。
sh "$work/$label/scripts/install-on-board.sh" "$work/$label"
```

安装脚本核验权限、软链接、文件摘要和配置，切换 `current` 并保留 `previous`。正在运行的服务会自动重启，本地就绪失败会尝试退回原版本。
若服务先前未启动，按脚本末尾的提示执行 `/etc/init.d/S95luckfox-tirtc start`。安装过程不会验证云端或音视频。

手工退回时停止服务，核对 `previous` 指向已知可用的本机发布目录，恢复该版应用链接、启动脚本和 DHCP 钩子再启动。
以原版备份为准。先查失败阶段与权限，避免用清空身份目录的办法排障。

## 首次使用

- 查看 `/etc/init.d/S95luckfox-tirtc status`。先确认进程运行和界面阶段，再分别检查 IP、时间、绑定和云端在线。
- 首次启动在屏幕上选择 Wi-Fi。等待网络地址和可信时间。已绑定设备应沿用旧身份。恢复失败时先备份状态并排查文件权限。
- 升级时，音量和亮度与声音授权分开处理。旧版没有授权记录，首次升级后需要本人重新开启声音检测、语音播报或语音唤醒。3.0 重启时只恢复当前绑定下已确认的开关。解绑、换设备身份或授权记录不匹配时保持关闭。
- 新设备在[设备绑定页面](https://xiaotai.chat/bind)或配套小程序中输入屏幕上的验证码。请勿分享验证码。默认收到有效云端授权后自动绑定，无需在设备上再点确认。只有身份可靠写入并读回核对两字段后才发送绑定回执。
- 如需本机二次确认，在编译时执行 `XIAOTAI_BIND_REQUIRE_LOCAL_CONFIRM=ON python3 tools/build_rv1106.py`。此模式下仅确认本人发起的请求。屏幕不可用时，受信本地用户可用 `tirtcctl binding` 读取验证码，授权后再查本次 `ticket`。用 `tirtcctl bind-confirm TICKET` 确认或 `tirtcctl bind-decline TICKET` 拒绝。新授权会使旧编号失效。请勿记录验证码。
- 点击表情开始 AI 对话，回复中再次点击可以打断。点击绿色电话时，若无联系人且启用微信则显示授权引导。只有一人时打开详情，多人时打开通讯录。选定联系人后再选可用的语音或视频操作。
- 多人对讲支持创建、加入、切换和退出。房间号为 6 位数字。开放房间的密码留空，有密码的房间输入完整的 4 位数字密码。按住讲话，松开收听。返回菜单后停止续报并保留房间关系。退出房间才解除分配。
- 打开对讲页、主动刷新或收到房间分配变更通知时才查询分配。启动和重连不主动查询。查询失败后重新进入对讲页即可重试。已连接房间的在线续报独立运行。
- 运行 `/userdata/luckfox-tirtc/current/bin/tirtcctl --help` 查看可用命令。无屏时首次配网及绑定仍需可用的本地操作通道。

### 会话与本地监测

- 表情页左滑到时钟，右滑返回。触摸和显示由独立驱动处理。只有画面时，先查看 /proc/bus/input/devices 是否有 Goodix，再对照触碰前后的 /proc/interrupts 中 gt911 的计数。静止时没有事件属于正常现象。排线操作前应切断开发板电源。
- 本板没有实体快捷键。其他板的默认实体快捷键优先呼叫首个微信联系人，走语音。AI 呼叫插件另行核对本次授权，查不到或重名就不拨。AI 对话中要手动开启摄像头上行，退出后重置。
- 网页实时查看需要已绑定的账号。远端声音和麦克风权限各自控制一个方向。正在通话时新的查看请求会被拒绝。查看期间来电先提示，拒接后继续查看，接听后才切换。
- 声音监测只在主动开启后采集符合条件的声音事件并提交云端分析。按需选择播报和冷却。离开页面不会自动关闭监测，停用请回到页面关闭。语音唤醒独立于声音监测。
- 视频监测在本地分析。基础版可筛查明火，启用配套人体模型后可增加跌倒检测。自动呼叫默认关闭，选定授权联系人并启用后可能发起真实微信视频呼叫。只做本地试验时保持自动呼叫关闭。检测可能漏报或误报。
- 需要重新接管摄像头时先等待首帧。期间可随时退出。交接完成再加载人体检测模型，失败时单独核对画面、明火与跌倒能力。切换横竖画面和恢复隐私开关后，重新检查首个可解码帧。

### 交互与救援

本板是全触摸设备，没有独立按键。下表列出用户入口和可核对的反馈。本地命令使用 `/userdata/luckfox-tirtc/current/bin/tirtcctl`，仅供有设备权限的人操作。启动、停止与回退遵循本页安装步骤。

| 操作 | 触摸入口 | 可用的本地命令或反馈 |
| --- | --- | --- |
| 配网 | 首页 Wi-Fi 图标，选择网络或添加隐藏网络 | 运行状态和 `status` 显示是否已获得 IP。首次配网依赖触摸与输入，`reconnect` 不接收新密码 |
| 绑定 | 设备设置 → 设备绑定，输入验证码后等待授权 | `binding`。仅开启二次确认时使用 `bind-confirm TICKET`、`bind-decline TICKET` |
| 接听、拒接和结束 | 在指定的来电卡片点接听或拒接。通话页点挂断 | 先查 `status`，从 `ringing` 中选择目标来电的 `ticket`。使用 `accept TICKET` 或 `reject TICKET`，通话中用 `hangup GEN` |
| 指定联系人 | 功能菜单 → 通讯录，选择联系人和通话方式 | 从 `contacts` 或 `wxcontacts` 的同一份结果取 `index` 和 `contacts_generation`，再用 `call INDEX audio BOOK` 或 `wxcall INDEX video BOOK` |
| AI 对话 | 首页点表情开始或打断，点“结束对话”退出 | `ai`、`interrupt GEN`、`hangup GEN`。有模型时可选 `wakeword medium`，用 `wakeword status` 确认 |
| 音量和亮度 | 设备设置中的滑杆 | `volume 37`、`brightness 79`，回看 `status`。数值范围分别为 0–100 和 5–100 |
| 救援 | 运行状态检查会话和网络，再使用受信终端 | 查启动服务、版本及 `previous` 指向。完全停止后才能恢复厂商媒体服务，保留身份与配网记录 |

把命令中的大写占位符替换为查询得到的十进制数字。`GEN` 取自当前 `status` 的 `generation`，`BOOK` 取自通讯录的 `contacts_generation`。房间操作如 `room ptt down ROOM` 和 `room ptt up ROOM` 使用 `status` 的 `room.action_generation`。原样复制数字，命令受理后再查状态。编号过期时，重新核对目标再操作。

语音唤醒只提供发起 AI 的入口。触屏故障时，已连接设备可以使用本地命令挂断、查看运行状态和退出。验收时应分别复核手势、听感、字幕、挂断、重启与回退。

## 规格

| 项目 | 硬件事实及范围 |
| --- | --- |
| 处理器和系统 | RV1106，ARMv7 Cortex-A7，Linux 5.10.160，uClibc 1.0.31，硬浮点 |
| 存储 | 探针记录 eMMC 7,818,182,656 字节，DDR 待读取板级证据，Flash 与 PSRAM 字段为空 |
| 显示和输入 | LF40-720720-ARK，720×720，32 位像素，Goodix 电容触摸 |
| 网络与采集 | Wi-Fi，MIS5001，板载音频编解码器 |
| 档位 | T3 候选，适配大屏完整触摸交互 |

## 音视频参数

- 麦克风采样为 16 kHz 单声道，扬声器输出为 16 kHz 双声道。设备与微信通话用 PCMA（`alaw`）8 kHz 单声道。Linux 工程启用 `XIAOTAI_LIVE_PACKET_AUDIO`，AI 双向用 Opus 16 kHz，区别于共享默认的 G.711 A 律 8 kHz。语音质量增强（VQE）使用包内配置。
- 微信在接听确认后订阅音频流 0，视频通话还订阅视频流 1。设备互呼只使用音频流 10，不启用摄像头。网页查看接收设备的 10 和 11，通过流 14 回传语音。
- “设备设置”中的“喇叭音量”统一调节本机的 AI 回复、通话、对讲和提示音。调到 0 时本机静音。麦克风开关独立控制对方能否听到本机声音。
- 摄像头上行 H.264，常规 1280×720，微信档 960×720，15 fps。微信编码器默认旋转 270°。隐私黑帧随编码方向切换。
- H.264 采集端连续 550 毫秒未交出帧时，同一次发送与隐私状态内最多重开相机一次。保留 3 秒未能发布的超时检查。取帧后若发生丢帧，等到带 SPS、PPS 的 IDR 关键帧再恢复发送。停止请求优先，驱动阻塞可能延迟收尾。
- 手机下行使用 MJPEG，微信默认请求 320×240，由独立解码线程裁剪、旋转后放入 720×512 区域。
- 本地监看使用 640×480 NV12。RGA 为可选缩放后端，默认 CPU 路径。实际帧率、声学效果和功耗待板测。

## 环境与依赖

推荐 Ubuntu 22.04 x86_64。先按[幸狐 SDK 环境说明](https://wiki.luckfox.com/zh/Luckfox-Pico-RV1106/SDK/SDK-Image-Compilation/)安装原厂编译依赖。使用 Linux 文件系统和无空格的工作路径，保留符号链接与执行权限。已有匹配输出，可跳过以下步骤。

在 `./build.sh lunch` 菜单依次选 **RV1106_Luckfox_Pico_Ultra、eMMC、Buildroot**。下方 `cmp` 用于核对 IPC 配置，若报差异请重新选择。使用普通用户编译。

先核对[SDK 和交叉工具链官方来源、版本与校验命令](../../../port/linux/rv1106/README.md#sdk-与交叉工具链)，再运行原厂编译。

```bash
sudo apt update
sudo apt install -y build-essential cmake git wget curl ca-certificates rsync patchelf nasm python3 python3-jsonschema python3-venv
git clone https://github.com/LuckfoxTECH/luckfox-pico.git "$HOME/luckfox-pico"
(
  set -e
  cd "$HOME/luckfox-pico"
  git checkout --detach 824b817f889c2cbff1d48fcdb18ab494a68f69d1
  ./build.sh lunch
  cmp .BoardConfig.mk project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk
  ./build.sh
)
```

保留 SDK 源码、工具链和完整输出，包括 Buildroot 的 curl 8.4.0、cJSON、OpenSSL，原厂媒体库和 VQE 配置。回到[从源码生成安装包](#从源码生成安装包)。USB 安装包只在本机使用，分发前请核对[第三方依赖与许可](../../../THIRD_PARTY.md)。

### 手动准备依赖（可选）

以下供分步编译和调试使用。一键编译已处理 TiRTC 和 LVGL。若使用默认 SDK 路径，先运行 `export SDK_ROOT="$HOME/luckfox-pico"`。

应用不提供或覆盖系统根证书。安装、升级或制作本地 eMMC 镜像前，确认系统中的 `/etc/ssl/certs/ca-certificates.crt` 是非空的 PEM 格式 CA 证书集，归 root 所有且仅 root 可写。制作镜像时校验底包已有的文件。

[平台检查](../../../port/linux/rv1106/tools/setup_sdk.py)校验提交、板型和 ABI。[构建工具](../../../tools/linux_inputs.py)按[官方来源](../../../net/rtc/sources.json)核对 TiRTC 归档与 5 个编译输入，按[界面版本记录](../../../tools/firmware/lvgl_sources.json)校验 LVGL 9.5.0。离线构建可将 `TIRTC_ARCHIVE` 和 `LVGL_SOURCE` 分别指向已下载的官方 SDK 和 LVGL 源码归档。

从小钛仓库根目录取得 [TiRTC 官网登记包](../../../net/rtc/sources.json)。上游包名是 rockchip-rv1103 standard 2.3.0。保持官方包内容不变。
下列命令要求 `TIRTC` 为新目录。已有匹配 SDK 时直接导出其目录。

```bash
set -e
export TIRTC="$HOME/tirtc-rv1103-2.3.0"
archive=$(python3 tools/tirtc_sources.py fetch rockchip-rv1103-linux --dest "$HOME/xt-sdk-cache")
python3 tools/tirtc_sources.py verify rockchip-rv1103-linux "$archive"
mkdir "$TIRTC"
tar xzf "$archive" --strip-components=1 -C "$TIRTC"
```

## 原理图与硬件资料

核对[硬件清单](../../../boards/luckfox/pico-ultra-w/board.json)、[旧版设备探针](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json)和[原厂基线](../../../port/linux/rv1106/third_party/firmware-baseline.json)。
具体 PCB 版本、接口电平和排线方向须以实物对应的原厂图纸为准。当前适配复用内核驱动。

## 开发

启动工程位于 [firmware/linux](../../../firmware/linux/README.md)。产品行为由[产品配置](../../../products/companion/product.json)选择。
设备接入顺序、异步回调及跨层接口见[架构说明](architecture.md)。改板卡时先核对实物，再生成板表。

## 编译

以下为[手动准备依赖](#手动准备依赖可选)后的分步命令，用于应用升级或自制整机镜像。在小钛仓库根目录执行。当前只支持 `default` 硬件变体。统一入口构建默认应用，第二条构建命令附加本地应用打包。Linux 应用使用独立的安装包，分发前须核对[第三方依赖与许可](../../../THIRD_PARTY.md)。

```bash
python3 tools/build.py --validate
python3 tools/build.py --board luckfox-pico-ultra-w
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/companion/product.json --package xt3-local
```

产物位于 `port/linux/rv1106/dist/`。上面的 xt3-local 包不嵌入模型，支持触摸发起 AI 和基础明火筛查。
`--rga` 使用原厂 RGA 头文件与库。`--rknn-include` 指向含 `rknn_api.h` 的授权目录。
跌倒筛查还需要板端的 `/oem/usr/lib/librknnmrt.so` 和 `/userdata/tirtc/vision/yolov5.rknn`，两者均由设备方按授权准备。

选装“你好小钛”时，同一次编译只选一套[模型与分类头](../../../core/media/sense/third_party/voicute-kws/wake_profiles.json)。

| 构建选择 | 输入 | 输出量化零点 |
| --- | --- | --- |
| `--kws-voice-r2` | 仓库自有的 [v9.3 Voice R2](../../../product/assets/models/nihaoxiaotai/nihaoxiaotai_v9.3_voice_r2_tflite)，直接读入 | -78 |
| `--kws` | 外部 `KWS_INPUT` 中已获授权的 `head.h` 和 `nihaoxiaotai-v9.3.tflite` 原版配对 | -70 |

两套配置分别验证模型、分类头、量化参数和推理库。缺件、混用或摘要不符会中止构建。推理库首次编译需要 Git 和可用的上游源码。
开启构建选项只提供能力。新设备初始关闭，联网绑定后在屏幕上选择灵敏度。来电、通话和播音时暂停监听。
安装后核对 `provenance/features.json` 中的 `wakeword`、`wake_profile`、`vision_rknn` 和 `rga`。

```bash
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/companion/product.json --package xt3-voice \
  --kws-voice-r2 --rga --rknn-include "$RKNN_INCLUDE"
```

若只需要语音唤醒，可省略最后一行的 `--rga --rknn-include "$RKNN_INCLUDE"`，并取消已有的 `RKNN_INCLUDE` 环境变量。

### 从源码生成安装包

**首次准备**　在 Linux 上按[环境与依赖](#环境与依赖)编好幸狐 SDK。已有匹配的 SDK 可直接用，默认目录为 `~/luckfox-pico`，其他位置请设置 `export SDK_ROOT=/实际路径`。首次编译需要联网。

在仓库根目录执行下列命令。方屏的 lcd480 主题使用[内置 LCD 字库](../../../app/ui_themes/lcd_kit/assets)。

```bash
python3 tools/build_rv1106.py
```

小钛复用板端的系统根证书。请按[烧录与安装指南](../../../boards/luckfox/pico-ultra-w/flash.md)先检查系统证书，原版 250607 可能需要单独配置。

将 **`port/linux/rv1106/dist/xiaotai-ultra-w.zip`** 复制到 Windows，核对编译时输出的 SHA-256 后解压。

[编译脚本](../../../tools/build_rv1106.py)校验幸狐 SDK，获取[登记的 TiRTC SDK](../../../net/rtc/sources.json)，编译应用和依赖，生成并校验本地安装包。有已解压的匹配 TiRTC 时可设置 `TIRTC`。依赖源码缓存在 `build/rv1106-deps/`。

- 默认包含 Voice R2 语音唤醒和 RGA 缩放。唤醒初始关闭，绑定后在设备设置里打开。
- 要启用跌倒筛查接口，编译前设置 `RKNN_INCLUDE` 指向已获授权的 `rknn_api.h` 所在目录。设备还需[匹配的运行库和模型](#编译)。
- 只需基础版时运行 `python3 tools/build_rv1106.py --basic`，保留触屏 AI 对话、通话和网页查看，跳过语音唤醒、RGA 和 RKNN。

### 为原厂系统制作应用安装包

沿用同一份幸狐 SDK 的完整构建输出，保留 libcurl 8.4.0 的许可文件。USB 安装包支持基础版或 Voice R2 版，首次安装会检查板型、原厂文件和应用摘要。见[官方底包与本地安装包校验](../../../boards/luckfox/pico-ultra-w/download/README.md)。

```bash
python3 port/linux/rv1106/scripts/pack_usb.py --sdk "$SDK_ROOT" \
  --package port/linux/rv1106/dist/xt3-local.tar \
  --output port/linux/rv1106/dist/xt3-local-usb.zip
```

### 制作整机固件

在 Linux 主机上用 Python 3.11 及以上版本，安装 `binutils`、`e2fsprogs` 和 `device-tree-compiler`。使用上文同一份干净的幸狐 SDK 完整构建输出，保留 `output/image/` 和 Buildroot 的 `output/images/rootfs.tar`。从仓库根目录运行，输出目录必须尚不存在。

```bash
python3 port/linux/rv1106/scripts/pack_emmc.py --sdk "$SDK_ROOT" \
  --package port/linux/rv1106/dist/xt3-local.tar \
  --output output/validation/3.0.0-candidate/rv1106
```

把 `xt3-local.tar` 换成已构建的 `xt3-voice.tar` 可制作带唤醒功能的镜像。程序仅在副本中装入应用、启动脚本和联网钩子，保留原厂引导与内核。首次启动通过 USB 调试，默认关闭原厂网络登录、文件共享、摄像头 RTSP 预览和开机测试音。设备使用系统校时。

交付目录含 `update.img`、`SHA256SUMS.txt`、构建信息和[烧录指南](../../../boards/luckfox/pico-ultra-w/flash.md)。打包时会回读分区并核对内容。整机首刷仍需在目标板验收。对外分发前应核对[第三方许可](../../../THIRD_PARTY.md)。

## 测试

在实板上用“欸，我在呢。诶，你好呀！😊”检查字幕的标点、缺字和表情显示。

主机测试需要 C 编译器、Python 3、pkg-config、jsonschema 以及 cJSON、curl、JPEG、Mosquitto 和 Opus 的开发包。[终端测试工作流](../../../.github/workflows/rv1106-terminal.yml)在两种系统接口实现上运行全部终端测试，缺少依赖时会报错。常规仓库检查可能跳过本机缺少依赖的测试，请以两条完整测试命令的结果为准。

```bash
python3 tools/check_3_0_boundaries.py
python3 tools/run_3_0_host_tests.py --jobs 1
python3 tools/run_terminal_tests.py --sanitize --jobs 2
python3 tools/run_terminal_tests.py --native --sanitize --jobs 2
bash tools/check.sh
```

SDK 的独立回归目标重用正式构建的静态库和安装包中的动态库。需要 `qemu-arm`、OpenSSL、readelf 和可监听本机回环端口的 Linux 主机。
以下示例接在 `--package xt3-local` 之后。测试证书仅在本次临时目录生效，不连接真实租户。

```bash
out=build/luckfox-pico-ultra-w-companion
sysroot="$SDK_ROOT/sysdrv/source/buildroot/buildroot-2023.02.6/output/host/arm-buildroot-linux-uclibcgnueabihf/sysroot"
cmake --build "$out" --target xt_arm_tests --parallel 2
python3 tools/tests/terminal_arm.py --build "$out" \
  --package port/linux/rv1106/dist/xt3-local --sysroot "$sysroot"
```

用例覆盖真实 ARM 程序启动、设备树兼容判断、线程回收、旧身份读取、HTTP 与 MQTT、首次自动绑定、可选的本机确认和持久化后的回执、房间续报、通话、识别接口、PCM 和压缩帧流转。启动测试用临时身份核对原绑定重启、密钥变更、设备编号变更和身份丢失后的授权状态。
云端为本机测试服务，硬件为受控输入。测试二进制不进入交付包。

增强版本在相同命令中将输出目录和安装包改为对应版本。启用模型时会额外运行唤醒测试。
以下可选数值比对以增强版为例。主机独立虚拟环境安装 `numpy==2.2.6` 与 `ai-edge-litert==2.5.0`，输入仅为合成数据。

```bash
out=build/luckfox-pico-ultra-w-companion-rknn-kws-voice-r2-rga
app=$PWD/port/linux/rv1106/dist/xt3-voice
cmake --build "$out" --target xt_arm_tests --parallel 2
python3 tools/tests/terminal_arm.py --build "$out" --package "$app" --sysroot "$sysroot"
fixture=$(mktemp)
qemu-arm -cpu cortex-a7 -L "$sysroot" \
  -E "LD_LIBRARY_PATH=$app/lib:$sysroot/lib:$sysroot/usr/lib" "$out/xt_test_wake" "$fixture"
python3 tools/tests/terminal_wake_reference.py "$fixture"
rm -f -- "$fixture"
```

在隔离测试目录可运行 `luckfox-tirtc --self-test`。实板验证顺序建议为音视频自检、配网和时间、绑定重启、普通与微信呼入呼出、AI、对讲、监看、断网恢复、停止与回退。
同一时间发起两路来电，验证只处理选中的一路。关闭识图后检查本地监看恢复。退出后检查原厂媒体进程是否恢复。

## 排查

| 现象 | 优先检查 |
| --- | --- |
| 进程启动失败 | 包内哈希、`current`、目录权限、`libxt-peripherals.so` 与依赖、设备树和 VQE 配置 |
| 等待校时或绑定不上 | `wlan0` 地址、DHCP、系统时间和受信 CA 文件。不要关闭证书验证 |
| 语音正常但视频没有画面 | 相机与 IQ 文件、对端视频订阅、摄像头开关、专用监看通道是否已释放 |
| 只能触摸唤起 AI | `provenance/features.json` 中的 `wakeword` 和授权模型配套情况 |
| 提示本地控制不可用 | 服务运行用户、`/run/luckfox-tirtc` 权限、同一目录下的单实例锁 |

## 验证状态与已知限制

[v3.0.0](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0)（build 1000）已编译，主机或 CI 已验证。重新编译的正式版镜像待实板验证。

### 历史记录

[rc.4](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4) 已编译，待实板验证。以下为历史记录，不能据此认定公开 ZIP 已在目标板完成首装。

已在隔离的 ARM 用户空间中，用幸狐 250607 原版分区完成应用安装验证，并在样机临时目录运行配置检查和离线回放。整机首刷、真实通话和相机故障恢复仍需按下表验收。

主机和模拟器可验证 ARM 应用的交叉编译与离线启动、模拟服务、媒体时序及 LVGL 界面。模拟设备树仅覆盖库加载和配置。[硬件探针](../../../boards/luckfox/pico-ultra-w/probe-report.hardware.json)记录的是样机硬件。下表列出当前构建仍需在目标板确认的项目。

| 项目 | 状态 | 验收方法 |
| --- | --- | --- |
| 安装与恢复 | 待实板验证 | 在匹配的系统上检查安装、重启、升级和回退，核对应用版本、绑定及配网状态。 |
| 显示与声音 | 待实板验证 | 左右滑动切换表情与时钟，调整亮度及音量，核对静音、恢复和重启后的设置。 |
| AI 对话 | 待实板验证 | 对照按下、首个音频包与实际出声的时间，听完整开场白。连续打断后确认上一轮停止，下一轮开头清晰。 |
| 相机与原厂服务 | 待实板验证 | 交替启动监测与视频通话，核对摄像头串行接口（CSI）报错后的首帧和关键帧。原厂进程停止超时时检查占用、恢复标记和资源归还。 |
| 微信通话 | 待实板验证 | 分别从设备和手机发起语音及视频通话，确认接听后双向有声、画面方向正确。记录流号和首包时间，并检查网络拥塞后画面恢复。 |
| 跨端互通 | 待实板验证 | 在授权测试账号上分别验证设备互呼、多人对讲、网页查看与通话抢占，覆盖挂断重拨和 Wi-Fi 断开重连。 |
| 可选模型与长时间运行 | 待实板验证 | 分别记录唤醒与检测效果、内存、温度和多轮启停结果。 |

记录板型、应用包校验值、测试模式、观测结果和恢复情况。仅在授权范围内测试摄像头、麦克风、告警和外呼。
