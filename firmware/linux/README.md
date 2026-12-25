# 嵌入式 Linux 应用入口

本工程把 3.0 的板卡、产品、业务模块、媒体管线和平台实现装配为用户态程序。板卡之间共用启动入口。
原有桌面虚拟设备仍使用自己的工程。首块实物目标见[幸狐 Pico Ultra W 指南](../../docs/boards/luckfox-pico-ultra-w/README.md)。

[共享构建入口](CMakeLists.txt)选择业务、媒体、网络和交互模块，并链接平台目标。
[RV1106 平台目标](../../port/linux/rv1106/target.cmake)只提供 Linux 端口、芯片库与设备配置。
新增 Linux 板卡时，先复用现有入口，再按需增加平台能力和板级描述。

## SDK 与交叉工具链

[幸狐 Ultra 官方说明](https://wiki.luckfox.com/Luckfox-Pico-Ultra/SDK/)使用 Ubuntu 22.04 x86_64。选 eMMC 版 Ultra W、Buildroot 和 IPC。SDK 仓库内含工具链，下载一次即可。以下 SHA-256 对应链接里的原厂文件。完整 Git 清单另行校验，不使用整机镜像的摘要代替。

| 组件 | 官方来源与版本 | 校验文件 | SHA-256 |
|---|---|---|---|
| Luckfox Pico SDK | [官方仓库](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1) · `824b817f889c2cbff1d48fcdb18ab494a68f69d1` | [Ultra eMMC IPC 配置](https://raw.githubusercontent.com/LuckfoxTECH/luckfox-pico/824b817f889c2cbff1d48fcdb18ab494a68f69d1/project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk) | `dd87a8e6be69dffd43e96a168f3f786ea70eabe8598e60cf8d7e4dcb4006cebd` |
| ARMv7 硬浮点 uClibc | [SDK 随附工具链](https://github.com/LuckfoxTECH/luckfox-pico/tree/824b817f889c2cbff1d48fcdb18ab494a68f69d1/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf) · GCC 8.3.0 | [arm-rockchip830-linux-uclibcgnueabihf-gcc](https://raw.githubusercontent.com/LuckfoxTECH/luckfox-pico/824b817f889c2cbff1d48fcdb18ab494a68f69d1/tools/linux/toolchain/arm-rockchip830-linux-uclibcgnueabihf/bin/arm-rockchip830-linux-uclibcgnueabihf-gcc) | `146a12266d534a8e527535bc0da6a233b7de7052ec19601696734f8e435f765a` |

详细步骤见[从干净环境搭建](../../port/linux/rv1106/README.md#从干净环境搭建)。以下命令供已有 Ubuntu 22.04 x86_64 原厂依赖的开发者使用。先从干净目录取固定版本，按 Ultra、eMMC、Buildroot 选择目标。

```bash
sudo apt update
sudo apt install -y build-essential gcc-multilib g++-multilib git ssh make gawk bc bison flex \
  autoconf gperf expect texinfo fakeroot cmake unzip zip file cpio rsync curl wget \
  libssl-dev libncurses5-dev pkg-config device-tree-compiler openssl ca-certificates \
  python-is-python3 python3-jsonschema python3-venv patchelf nasm
export SDK_ROOT="$HOME/luckfox-pico"
git clone https://github.com/LuckfoxTECH/luckfox-pico.git "$SDK_ROOT"
(
  set -e
  cd "$SDK_ROOT"
  git checkout --detach 824b817f889c2cbff1d48fcdb18ab494a68f69d1
  tc=arm-rockchip830-linux-uclibcgnueabihf
  cfg=project/cfg/BoardConfig_IPC/BoardConfig-EMMC-Buildroot-RV1106_Luckfox_Pico_Ultra-IPC.mk
  echo "dd87a8e6be69dffd43e96a168f3f786ea70eabe8598e60cf8d7e4dcb4006cebd  $cfg" | sha256sum -c -
  echo "146a12266d534a8e527535bc0da6a233b7de7052ec19601696734f8e435f765a  tools/linux/toolchain/$tc/bin/$tc-gcc" | sha256sum -c -
  ./build.sh lunch
  cmp .BoardConfig.mk "$cfg"
  ./build.sh
)
```

在小钛仓库根目录准备字体生成环境。首次构建会校验[官方字体与许可证](../../app/status_panel/companion/assets/fonts/manifest.json)，已有对应 TTF 可设置 `XIAOTAI_UI_FONT`。

```bash
python3 -m venv --system-site-packages build/rv1106-venv
. build/rv1106-venv/bin/activate
python3 -m pip install --only-binary=:all: --require-hashes -r app/status_panel/companion/tools/requirements.txt
```

随后[准备 TiRTC 及应用依赖](../../port/linux/rv1106/README.md#准备应用依赖)。在应用仓库根目录运行下列命令。

## 从仓库根目录开始

```bash
python3 tools/build.py --validate
python3 tools/build.py --board luckfox-pico-ultra-w --dry-run
python3 tools/build_linux.py --board boards/luckfox/pico-ultra-w/board.json \
  --product products/smart-terminal/product.json --generate-only
```

生成结果位于 `build/luckfox-pico-ultra-w-smart-terminal/generated/`。完整构建需要已编译的匹配 SDK、官网 TiRTC 解包目录和 Linux 工具。
SDK 路径由 `SDK_ROOT` 和 `TIRTC` 提供。`python3 tools/build.py --board luckfox-pico-ultra-w` 执行标准构建。

## 启动与退出

1. `main.c` 把应用入口传给进程端口。`port/linux/rv1106/program.c` 在访问板端状态前处理参数与运行目录锁。只有设备路径才加载外设共享库。
2. [实机装配](../../core/desk/companion/assembly.c)使用 [3.0 应用启动接口](../../common/framework/include/xiaotai/app_start.h)。⑤ 初始化生成的板表，② 通过服务和媒体接口连接真实设备，③ 在所有者线程仲裁资源。主循环向显示服务传递亮度值并处理退出。桌面样例继续使用自己的回环装配。
3. 可执行文件通过 `tirtcctl` 软链接进入本地控制模式。套接字默认仅允许同一有效用户，应用启动锁拒绝第二个实例。
4. 停止时先撤销输入源并等媒体、连接和异步写入收尾。若超时，进程退出并由守护程序重试，避免释放仍在使用的缓冲区。

`--self-test` 在临时状态目录启动框架和工作线程。`--offline` 必须同时指定绝对路径的 `--state-dir` 和 `--run-dir`。
这两个模式不启动配网、摄像头和云连接。`--check-config` 检查厂商库、网卡、信任库及音频配置，不发起云端注册。`--recover-media` 仅用于停机后恢复本机的媒体占用。重复使用活跃的运行目录会返回 75，安装前的配置预检使用独立的临时目录。

## 复核

[架构与设备接入](../../docs/boards/luckfox-pico-ultra-w/architecture.md) 说明层间依赖、动作、租约及验证项。
`xt_panel_replay` 只用于测试，和发布目标使用同一份 LVGL、字体与页面代码，画面来自内存显示服务。
