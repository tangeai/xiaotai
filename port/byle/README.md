<!-- SPDX-License-Identifier: MIT -->
# 百里 JL701N / BR28 开发基线

在 Windows x64 上先验证两件事。百里编译器能否编译 3.0 的系统、时钟和 KV 头文件，以及 Build 31 的九份补丁能否在固定 SDK 上重复应用。这里不链接固件，不接触下载器。

按 [ADR 0002](../../docs/adr/0002-byle-jl701n-platform.md) 约定，平台实现归 `port/byle/`，共享工程归 `firmware/byle/app/`。本步骤不注册板卡或声明可用的平台能力。

## 取得并核对工具

使用 Git Bash、Git for Windows 2.45.2 和 Python 3.11 以上版本。下文从 3.0 仓库根目录执行，在仓库外新建工作目录。SDK 和工具链需要从厂商取得，可能需要百里开发者账号。

| 来源 | 锁定对象 | SHA-256 |
|---|---|---|
| [百里开发平台](https://www.byle-tech.com/platform) | Windows x64 安装包 `ByleStudio Setup 1.1.15.exe` | `ad48fc99fcef9dc23a81de6bea57d0efe43ca73be9427cf8b76d1b8f42bc09b3` |
| 上述安装包内的 pi32 工具链 | `pi32/bin/clang.exe` 4.0.1，目标 `pi32v2`，CPU `r3` | `08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6` |
| [百里 AI Audio UI SDK](https://git.byle-account.cn/byle/byle_ai_audio_ui_sdk.git) | `e7d78bb0431444f1da1151e53ecac5590b4d6460` 的未压缩 Git TAR 归档 | `d19d2e98fe73668807b43f732b7133dd21453cc32fbb831a986623bf7f469fe1` |

这些摘要来自本次基线实测。SDK 通过 Git 交付，归档按下文命令生成。安装包摘要只适用于表中版本，厂商下载页可能更新。若旧版不可用，向厂商取得同版安装包。校验失败时停止，不沿用其他版本。

将官方安装包放在仓库外，设置 `BYLE_INSTALLER` 为它在 Git Bash 中的路径。校验后按安装向导完成安装。

```bash
set -euo pipefail
: "${BYLE_INSTALLER:?set BYLE_INSTALLER to the ByleStudio 1.1.15 installer}"
printf '%s  %s\n' ad48fc99fcef9dc23a81de6bea57d0efe43ca73be9427cf8b76d1b8f42bc09b3 "$BYLE_INSTALLER" | sha256sum -c -
"$BYLE_INSTALLER"
```

将 `BYLE_PI32_DIR` 设为安装目录下的 `pi32` 目录。验证编译器和三个待实现的端口符号。

```bash
set -euo pipefail
: "${BYLE_PI32_DIR:?set BYLE_PI32_DIR to the installed pi32 directory}"
tc="$(cygpath -u "$BYLE_PI32_DIR")"
printf '%s  %s\n' 08499e083b797f6652122a1e76bac7195bc112e74073525c1cb0e12f68929ec6 "$tc/bin/clang.exe" | sha256sum -c -
"$tc/bin/clang.exe" --version
work="$(mktemp -d ../byle-baseline.XXXXXXXX)"
"$tc/bin/clang.exe" -target pi32v2 -mcpu=r3 -integrated-as -std=c11 -Oz -Werror \
  -isystem "$tc/pi32v2-include" -I port/include -c port/byle/tests/abi_probe.c -o "$work/abi_probe.o"
"$tc/bin/llvm-objdump.exe" -h "$work/abi_probe.o"
"$tc/bin/llvm-nm.exe" -u "$work/abi_probe.o"
```

目标格式应为 `ELF32-pi32v2`。未定义符号应只有 `xiaotai_time_us`、`xiaotai_clock_unix_ms` 和 `xiaotai_kv_init_boot`。此步骤验证 32 位目标上的公开声明和对齐约束。完整链接、启动和栈水位需要另行验证。

## 在隔离副本重放 Build 31

继续使用同一 Git Bash 窗口。按 [版本清单](../../third_party/byle-sdk.pin) 获取 SDK 和[历史补丁](https://github.com/tangeai/xiaotai/tree/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party/patches)。保留 SDK 父提交用于错误版本测试。参考分支只取指定文件，无需检出旧应用或预编译库。

```bash
byle_pin() {
  python -c 'import json,sys; print(json.load(open("third_party/byle-sdk.pin", encoding="utf-8"))[sys.argv[1]])' "$1"
}
sdk="$work/sdk"
ref="$work/build31"
git clone -c core.autocrlf=false --no-checkout "$(byle_pin repo)" "$sdk"
git -C "$sdk" checkout --detach "$(byle_pin commit)"
git -C "$sdk" -c tar.umask=0002 archive --format=tar "$(byle_pin commit)" | sha256sum
git init -q "$ref"
git -C "$ref" remote add origin https://github.com/tangeai/xiaotai.git
git -C "$ref" fetch --depth=1 --filter=blob:none origin "$(byle_pin build31)"
git -C "$ref" restore --source=FETCH_HEAD --worktree -- third_party/byle-sdk.pin \
  third_party/patches third_party/tools/{byle_patchset,apply_byle_patches,check_byle_patches}.py
python -B third_party/tools/verify_byle_baseline.py --sdk "$sdk" --reference "$ref"
```

材料齐备后可离线重复最后一条命令。脚本校验 SDK 提交及归档，再在临时克隆里验证错误版本拒绝、预检零写入、首次更新 25 个文件、再次应用内容不变、最终 25 个文件通过原工具核验。输入 SDK 的本地修改不参与重放。

`reference_sha256` 覆盖原清单、三个脚本、`series` 及九个模板。文件按相对 `third_party/` 的路径排序，CRLF 归一为 LF 后各取 SHA-256。每行由小写十六进制摘要、两个空格、路径和 LF 组成，对全部行再取 SHA-256。脚本仅运行核对过的临时副本。

旧模板 `0001` 和 `0006` 仍引用旧平台和工程路径。重放只用于核对迁移前的行为。3.0 的平台实现和最小工程需单独适配这些依赖。请勿提交 SDK、安装包、目标文件或固件。
