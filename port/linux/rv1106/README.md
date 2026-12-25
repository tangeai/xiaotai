# 幸狐 Pico Ultra W 平台移植

## SDK 与交叉工具链

[幸狐 Ultra 官方说明](https://wiki.luckfox.com/Luckfox-Pico-Ultra/SDK/)使用 Ubuntu 22.04 x86_64。选 eMMC 版 Ultra W、Buildroot 和 IPC。SDK 仓库内含工具链，下载一次即可。以下 SHA-256 对应链接里的原厂文件。完整 Git 清单另行校验，不使用整机镜像的摘要代替。

| 组件 | 官方来源与版本 | 校验文件 | SHA-256 |
|---|---|---|---|
| Luckfox Pico SDK | [官方仓库](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1) · `824b817f889c2cbff1d48fcdb18ab494a68f69d1` | [Ultra eMMC IPC 配置](https://raw.githubusercontent.com/LuckfoxTECH/luckfox-pico/824b817f889c2cbff1d48fcdb18ab494a68f69d1/project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk) | `dd87a8e6be69dffd43e96a168f3f786ea70eabe8598e60cf8d7e4dcb4006cebd` |
| ARMv7 硬浮点 uClibc | [SDK 随附工具链](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf) · GCC 8.3.0 | [arm-rockchip830-linux-uclibcgnueabihf-gcc](https://raw.githubusercontent.com/LuckfoxTECH/luckfox-pico/824b817f889c2cbff1d48fcdb18ab494a68f69d1/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc) | `146a12266d534a8e527535bc0da6a233b7de7052ec19601696734f8e435f765a` |

### 从干净环境搭建

用普通用户在 Linux 文件系统操作，路径不要包含空格。使用 Bash。已有固定版本和配套编译产物时只需执行校验段。在 `lunch` 菜单依次选 `RV1106_Luckfox_Pico_Ultra`、`eMMC`、`Buildroot`，由 `cmp` 确认选择正确。

```bash
sudo apt update
sudo apt install -y build-essential gcc-multilib g++-multilib git ssh make gawk bc bison flex \
  autoconf gperf expect texinfo fakeroot cmake unzip zip file cpio rsync curl wget \
  libssl-dev libncurses5-dev pkg-config device-tree-compiler openssl ca-certificates \
  python-is-python3 python3-jsonschema python3-venv patchelf nasm
export SDK_ROOT="$HOME/luckfox-pico"
git clone https://github.com/LuckfoxTECH/luckfox-pico.git "$SDK_ROOT"
git -C "$SDK_ROOT" checkout --detach 824b817f889c2cbff1d48fcdb18ab494a68f69d1
```

以下命令同时检查 SDK 全部路径及 Git 对象清单、随附工具链子树和两个实际文件。任一校验失败请停止，核对版本、下载是否完整及是否有本地修改。

```bash
(
  set -eo pipefail
  cd "$SDK_ROOT"
  test "$(git rev-parse HEAD)" = 824b817f889c2cbff1d48fcdb18ab494a68f69d1
  tc=arm-rockchip830-linux-uclibcgnueabihf
  tools=tools/linux/toolchain/$tc
  cfg=project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk
  git ls-tree -rz HEAD | sha256sum | grep '^40b031c7b1320831c474b2deec23b6bde624140c4f47ca89e1dfd10689d31b34 '
  git ls-tree -rz HEAD -- "$tools" | sha256sum | grep '^f1c10de71ca7bf400844e624a963ba8d049a40acc494aafb3eeb2f51f8389858 '
  echo "dd87a8e6be69dffd43e96a168f3f786ea70eabe8598e60cf8d7e4dcb4006cebd  $cfg" | sha256sum -c -
  echo "146a12266d534a8e527535bc0da6a233b7de7052ec19601696734f8e435f765a  $tools/bin/$tc-gcc" | sha256sum -c -
  test "$("$tools/bin/$tc-gcc" -dumpfullversion)" = 8.3.0
)
```

校验通过后编译原厂系统，保留源码树、交叉工具链和完整输出。首次构建还会下载 Buildroot 依赖。

```bash
(
  set -e
  cd "$SDK_ROOT"
  ./build.sh lunch
  cmp .BoardConfig.mk project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk
  ./build.sh
)
```

## 准备应用依赖

`SDK_ROOT` 指向刚刚编译的目录，需保留 Buildroot sysroot、MPI/ISP、VQE、curl、cJSON 和 OpenSSL。回到小钛仓库根目录，按 [Linux 工程](../../../firmware/linux/README.md#sdk-与交叉工具链)准备并激活字体工具环境。已有同版 TiRTC 时直接设置 `TIRTC` 路径，跳过下载与解压。

```bash
set -e
export TIRTC="$HOME/tirtc-rv1103-2.3.0"
archive=$(python3 tools/tirtc_sources.py fetch rockchip-rv1103-linux --dest "$HOME/xt-sdk-cache")
python3 tools/tirtc_sources.py verify rockchip-rv1103-linux "$archive"
mkdir "$TIRTC"
tar xzf "$archive" --strip-components=1 -C "$TIRTC"
```

```bash
python3 tools/tirtc_sources.py check
python3 tools/build.py --validate
python3 tools/build.py --board luckfox-pico-ultra-w
```

如需按文件排查 ABI、工具链或板型，可查看[环境检查](tools/setup_sdk.py)和[原厂基线](third_party/firmware-baseline.json)。官方 TiRTC 包使用 `rockchip-rv1103` 名称，登记见[来源清单](../../../net/rtc/sources.json)。[Linux 工程](../../../firmware/linux/README.md)说明如何选择板卡。请勿将依赖缓存、系统镜像或生成的应用包提交到 Git。
