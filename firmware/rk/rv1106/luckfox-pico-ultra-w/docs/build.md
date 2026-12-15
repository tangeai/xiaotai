# 从官方 SDK 构建 RV1106 应用

使用 **Ubuntu x86_64 和 Bash**。本指南以 Ubuntu 22.04 为例，应用和 SDK 放在支持大小写、符号链接及 Unix 权限的 Linux 文件系统（如 ext4）。也可以在 Ubuntu 虚拟机内编译，在 Windows 上烧录。

## 1. 准备 Ubuntu 和应用目录

先安装幸狐 SDK 及应用的构建工具。其他发行版的软件包名可能不同。

```bash
sudo apt-get update
sudo apt-get install -y build-essential git gcc-multilib g++-multilib module-assistant \
  expect gawk texinfo libssl-dev bison flex fakeroot cmake unzip gperf autoconf \
  automake libtool device-tree-compiler libncurses5-dev pkg-config bc python3 \
  python-is-python3 openssl file cpio rsync wget curl ca-certificates patchelf nasm \
  xz-utils zstd bzip2 patch util-linux
```

首次从 GitHub 获取应用时，在同一个终端运行以下命令。

```bash
mkdir -p ~/rv-work
cd ~/rv-work
git clone https://github.com/tangeai/xiaotai.git
cd xiaotai
```

已有源码可跳过克隆。从仓库根目录运行下面的命令。后续步骤使用同一终端，`RV_APP_DIR` 指向带有本应用 `Makefile` 的目录，两套 SDK 都放在应用源码外。

```bash
mkdir -p ~/rv-work
export RV_REPO_DIR="$PWD"
export RV_APP_DIR="$RV_REPO_DIR/firmware/rk/rv1106/luckfox-pico-ultra-w"
export SDK_ROOT="$HOME/rv-work/luckfox-pico"
export TIRTC="$HOME/rv-work/tirtc-rv1103"
ls "$RV_APP_DIR/Makefile" "$RV_APP_DIR/scripts/build-release.sh"
```

## 2. 取得固定版本的幸狐 SDK 并编译整板系统

在 `~/rv-work` 执行下面的命令。该版本使用 Linux 5.10、Buildroot 和 ARMv7 hard-float 工具链。SDK 的板级配置及版本见[参考板基线](../third_party/firmware-baseline.json)和[幸狐该版本的中文说明](https://github.com/LuckfoxTECH/luckfox-pico/blob/824b817f889c2cbff1d48fcdb18ab494a68f69d1/README_CN.md)。

```bash
cd ~/rv-work
git clone https://github.com/LuckfoxTECH/luckfox-pico.git
cd luckfox-pico
git checkout --detach 824b817f889c2cbff1d48fcdb18ab494a68f69d1
export SDK_ROOT="$PWD"
export PATH="$SDK_ROOT/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin:$PATH"
arm-rockchip830-linux-uclibcgnueabihf-gcc -dumpmachine
./build.sh lunch
```

在菜单中按板名选 **RV1106 Luckfox Pico Ultra、eMMC、Buildroot**。Ultra W 参考机使用文件名含 `Pico_Ultra-IPC` 的配置。下面的命令逐步校验板型、编译系统和生成整包镜像。某一步失败会停止后续步骤；若板型不匹配，重新选择板型。完整构建会下载依赖并生成 sysroot、瑞芯微媒体库和 Linux 镜像。等它成功，再构建应用。

```bash
cmp -s .BoardConfig.mk \
  "$SDK_ROOT/project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk" &&
  ./build.sh &&
  { test -f output/image/update.img || ./build.sh updateimg; } &&
  ls -lh output/image/update.img
```

使用[幸狐 Gitee 镜像](https://gitee.com/LuckfoxTECH/luckfox-pico)时，将上面的克隆与版本选择命令替换为下面四行，然后继续设置工具链并编译。该提交的 `tools` 是子模块，初始化后才能运行交叉编译器。

```bash
git clone https://gitee.com/LuckfoxTECH/luckfox-pico.git
cd luckfox-pico
git checkout --detach aaecc58d9366685751914373b774ec6a7d9b18db
git submodule update --init --recursive
```

已有这套 SDK 的完整构建输出时，可复用此目录。首次刷机按[全量烧录](flash.md)操作，日常更新应用从下面继续。

## 3. 取得配套的 TiRTC C SDK

本项目使用 **Rockchip RV1103 / arm-rockchip830-linux-uclibcgnueabihf / standard 2.3.0**。RV1103 是 TiRTC 包的名称，工具链与本项目的 RV1106 目标兼容。以下命令从[探鸽官方 SDK 仓库](https://docs.tange.ai/products/tirtc/download.html)获取固定版本，验证 SHA-256 后解包。已下载同一包时，可把 `TIRTC` 指向解压目录。

```bash
cd ~/rv-work
name=tirtc__rockchip-rv1103__arm-rockchip830-linux-uclibcgnueabihf__v2.3.0__standard
url=https://repo-sdk.tange-ai.com/repository/tirtc-sdks/releases/rockchip-rv1103
curl -fL "$url/$name/$name.tgz" -o "$name.tgz"
printf '%s  %s\n' d1aa7e99abe66c3826e177ceb8f478afa1d77c964874e7d772f4d2d27098a62b "$name.tgz" \
  | sha256sum -c - && mkdir tirtc-rv1103 &&
  tar -xzf "$name.tgz" -C tirtc-rv1103 --strip-components=1
ls tirtc-rv1103/include/tirtc/tiRTC.h tirtc-rv1103/lib/libTiRTC.a
```

若 SDK 存放位置不同，从应用目录使用 `export SDK_ROOT=/路径/luckfox-pico` 和 `export TIRTC=/路径/tirtc-rv1103` 指定。准备脚本默认按[官方 2.3.0 校验清单](../third_party/tirtc-rv1103-2.3.0.sha256)核对四份头文件及静态库。使用供应方批准的定制 SDK 时，指定配套的可信清单后，继续使用相同的构建命令：

```bash
export TIRTC=/路径/已批准的定制SDK
export TIRTC_SHA256_MANIFEST=/路径/已核对的定制SDK.sha256
```

清单使用与官方清单相同的五个相对文件名和 `sha256sum` 格式。请向供应方或管理该构建的发布人员取得校验值。恢复官方构建时，重新设置 `TIRTC` 并执行 `unset TIRTC_SHA256_MANIFEST`。

使用供应方定制包时，确认它支持平台下发的 SDP 协商地址，并在板上分别接通 AI、微信与房间。定制库需从供应方获取。

默认使用 HTTPS 进行 SDP 协商。如果平台下发 HTTP 地址，先向供应方确认 SDK 支持情况，并优先获取 HTTPS 端点。参考系统为旧端点保留了以下两项独立配置。只有产品所有者明确接受该端点会以明文传输本次连接凭证和 SDP 时，才应启用对应项。

| 业务 | 板端配置文件 | 文件内容（须精确匹配） |
| --- | --- | --- |
| 微信通话 | `/userdata/tirtc/allow-wxvoip-http` | `wxvoip-cn01.tange365.com:18006` |
| 多人房间 | `/userdata/tirtc/allow-room-http` | `room-server-101.tange365.com:7881` |

两份文件默认均不存在。若经授权启用，请使用 root 所有、权限为 `0600` 的普通文件。变更于下次启动服务时读取；撤销时移除对应文件。此配置需要配套的供应方 SDK，适用端点与检查条件见[板端启动脚本](../scripts/S95luckfox-tirtc)。

## 4. 一条命令构建首个应用包

```bash
cd "$RV_REPO_DIR"
python3 tools/build.py --board rv1106 --app-version customer-001
sha256sum "$RV_APP_DIR/dist/customer-001.tar"
```

统一入口调用本工程的构建脚本，下载固定版本 LVGL，编译默认触屏版和媒体依赖并打包。省略 `--app-version` 时自动生成应用包标签，构建完成时会打印应用包路径。运行完成后，按[应用安装与更新](deploy.md)把普通 tar 上传到板上。已有匹配系统的开发板可直接安装。首次刷机按[全量烧录](flash.md)准备 Linux 系统。

如要分步排查首次构建，或者复用已经准备好的依赖重新编译，使用下面两节。

`--app-version` 对应 `APP_VERSION`，只用于标识应用包和部署目录。设备向 `/v1/device/profile` 上报 `firmware_family=xiaotai`、[Makefile](../Makefile) 中固定的三段产品版本和整数构建号。构建号由 `flock` 保护，在同一工作目录的 `.deps/BUILD_NUMBER` 递增，默认包和 RKNN 包共用计数。构建失败可能消耗编号，单独打包不会递增。更换构建机或清理 `.deps` 前须保存计数，正式发布要按该板最后使用的构建号续编。可从包内 `provenance/features.json` 核实本次身份。

## 5. 分步准备应用依赖

在应用目录中执行，沿用第 1 步的 `SDK_ROOT` 和 `TIRTC`。第一条命令检查板型、交叉编译器、关键 BSP 产物与 TiRTC 头文件，核对静态库的 ELF32/ARM 类型，输出实际 TiRTC 静态库的 SHA-256，再取得固定版本的 LVGL。第二条可在断网时重新核对已经准备好的文件。已有同一提交的 LVGL 源码时，首次运行可以附加 `--lvgl-source /实际路径/lvgl`。

```bash
python3 tools/setup_sdk.py
python3 tools/setup_sdk.py --check
bash scripts/build-media-deps.sh
bash scripts/build-video-jpeg.sh arm
```

Opus、Mosquitto 和 libjpeg-turbo 按脚本指定的版本构建到应用目录下的 `.deps/`；LVGL 在 `vendor/lvgl/`。板级 SDK 提供 Rockit、RKAIQ、VQE、目标系统的 OpenSSL、curl 与 cJSON。若提示缺少 `openssl/ssl.h` 或 `librockit.so`，先核对第 2 步构建结果；缺少 `-lcurl` 或 `-lcjson` 时，检查目标 Buildroot 的 libcurl、cJSON 开发文件及启用配置，重新生成目标 sysroot。参考 Ultra W 配置已经启用 `BR2_PACKAGE_CJSON=y` 和 `BR2_PACKAGE_LIBCURL=y`。可直接核对[幸狐板级配置](https://github.com/LuckfoxTECH/luckfox-pico/blob/824b817f889c2cbff1d48fcdb18ab494a68f69d1/project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk)及[对应 Buildroot 配置](https://github.com/LuckfoxTECH/luckfox-pico/blob/824b817f889c2cbff1d48fcdb18ab494a68f69d1/sysdrv/tools/board/buildroot/luckfox_pico_w_defconfig)。

## 6. 分步编译、打包和安装

以下使用版本名 `customer-001`；后续修改换一个新版本名和构建目录，尤其是调整 `KWS`、工具链或编译选项时。在同一个终端保留 `SDK_ROOT` 和 `TIRTC`。

```bash
make -j4 BUILD=build-customer-001 APP_VERSION=customer-001
file build-customer-001/luckfox-tirtc
python3 scripts/package.py --build-dir build-customer-001 --release customer-001
ls -lh dist/customer-001.tar
sha256sum dist/customer-001.tar
```

`--release` 须与该构建的 `APP_VERSION` 一致。升级本工具后，旧构建若提示缺少版本信息，请按上面的 `make` 命令重新编译。需要对同一组产物重复打包比对时，在打包前执行 `export SOURCE_DATE_EPOCH=$(git log -1 --format=%ct)`，并使用同一工具环境。这样普通 tar 以及 gzip 头都会使用固定的时间戳。

`file` 应报告 32 位 ARM ELF。包内有主程序 `luckfox-tirtc`、本地控制入口 `tirtcctl`、守护程序、配置、运行库、安装器和校验清单。用生成的**普通 tar** 按[应用安装与更新](deploy.md)通过 ADB 安装，然后按[功能与操作](features.md)配网、绑定并发起首次通话。要练习一次从代码改到设备，见[产品二次开发](development.md)。

## 可选：启用本地语音唤醒

默认 `KWS=0`。第一次开发建议先点触屏启动 AI，验证设备、绑定与声音。要启用“你好小钛”，自行取得授权并把同一 v9.3 版本的模型放到 `assets/kws/nihaoxiaotai-v9.3.tflite`、配套分类权重放到 `assets/kws/head.h`。核对两个输入后，在应用目录执行：

```bash
printf '%s  %s\n' \
  1dcfe29a10733ec272854bfbafb8a231f10bf3b0399cf6192cc08b38006fac78 assets/kws/nihaoxiaotai-v9.3.tflite \
  cc0364fa603a43c90d9de0b0fc39587c7c4d3350c3d1537b7018cf3a923d1a1e assets/kws/head.h \
  | sha256sum -c -
bash scripts/build-kws-runtime.sh arm
make -j4 KWS=1 BUILD=build-customer-kws-001 APP_VERSION=customer-kws-001
python3 scripts/package.py --build-dir build-customer-kws-001 --release customer-kws-001
```

唤醒模型和分类权重会进入生成的可执行文件。对外分发此版本前，请确认模型授权涵盖这一用途。更换唤醒词或模型结构，需要同步适配前处理、输出及阈值。见[可选模型说明](../assets/kws/README.md)和[第三方条款](../THIRD_PARTY_NOTICES.md)。

## 本地视频监测

明火筛查随应用编译。启用跌倒筛查时，自行取得有权使用的 RV1106 人体模型和 `rknn_api.h`。参考配置使用[幸狐 RKNN 示例的固定版本](https://github.com/LuckfoxTECH/luckfox_pico_rknn_example/tree/16ef54a2ad56211287d6064d5a5cd52570f50746/example/luckfox_pico_yolov5)，配套头文件位于该仓库的 `include/rknn/`。头文件仅在构建时使用，运行时从板上的 `/oem/usr/lib/librknnmrt.so` 加载 RKNN。参考模型单独部署，使用和分发须遵循原权利人的条款。详见[第三方说明](../THIRD_PARTY_NOTICES.md)。

从总仓库根目录构建带 RKNN 支持的应用包，然后按[应用安装与更新](deploy.md)安装。

```sh
RKNN_INCLUDE=/path/to/luckfox_pico_rknn_example/include/rknn \
  python3 tools/build.py --board rv1106 --app-version customer-vision-001
```

在电脑上核对[参考模型](https://raw.githubusercontent.com/LuckfoxTECH/luckfox_pico_rknn_example/16ef54a2ad56211287d6064d5a5cd52570f50746/example/luckfox_pico_yolov5/model/yolov5.rknn)的 SHA-256。执行 ADB 命令前确保板子空闲、视频监测关闭，并按安装指南确认目标序列号和 root 权限。检查 `/tmp` 和 `/userdata` 各有约 8 MiB 可用空间。

```sh
sha256sum yolov5.rknn
# 应输出 7e72c8caa060ea15d69109e4af6c1f80005cbd1be14bbe1f6f2af9175861c44a
adb shell 'test -r /oem/usr/lib/librknnmrt.so && mkdir -m 700 /tmp/rv1106-model-setup' &&
  adb push yolov5.rknn /tmp/rv1106-model-setup/yolov5.rknn
```

上传成功后输入 `adb shell`。在板端再次校验，再用同一文件系统上的临时文件替换模型。

```sh
umask 077
cd /tmp/rv1106-model-setup &&
  printf '%s  %s\n' 7e72c8caa060ea15d69109e4af6c1f80005cbd1be14bbe1f6f2af9175861c44a yolov5.rknn |
    sha256sum -c - &&
  model_dir=/userdata/tirtc/vision &&
  mkdir -p "$model_dir" &&
  test ! -d "$model_dir/yolov5.rknn" &&
  test ! -L "$model_dir/yolov5.rknn" &&
  model_tmp=$(mktemp "$model_dir/.yolov5.rknn.XXXXXX") &&
  cp yolov5.rknn "$model_tmp" &&
  mv -f "$model_tmp" "$model_dir/yolov5.rknn" &&
  rm -f yolov5.rknn &&
  cd / && rmdir /tmp/rv1106-model-setup
```

完成后在屏幕开启视频监测，检查跌倒筛查状态。缺少构建时的 RKNN 头文件、板端运行库或模型时，页面仍可运行明火筛查，并提示跌倒模型不可用。
