# 小钛固件的私有构建镜像

两套配方供有相应授权的维护者在可信 Linux x86_64 主机上运行。使用干净检出、Python 3、Docker Buildx 和本地 BuildKit。依赖下载需要网络。构建环境固定 Ubuntu 22.04 镜像摘要、SDK 提交、交叉编译器和 TiRTC 输入。系统包仓库与上游构建依赖可能更新，工作流只消费完成验收的镜像摘要。

## 准备输入

- [BK7258 配方](bk7258/Dockerfile)使用[原厂构建指南](../../../firmware/beken/app/README.md)中的 GNU Arm 10.3.1 归档和 BK-AVDK `398cab28`。将 `GNU_ARM_ARCHIVE` 指向 `gcc-arm-none-eabi-10.3-2021.10-x86_64-linux.tar.bz2`，将 `BK_TIRTC_LIB` 指向获授权的 TiRTC 2.6.3 mini 原始 `libTiRTC.a`，均用绝对路径。BuildKit 以文件挂载这两项输入。镜像保留校验后的库供编译，禁止公开镜像或导出构建缓存。仓库的[来源清单](../../../net/rtc/sources.json)只有此包逐文件的 SHA-256，构建时核对库、头文件、说明和 ABI，运行时再用当前清单复核。换输入时使用新的干净构建器，挂载内容不参与缓存键。
- [补丁脚本](bk7258/apply.sh)按[平台脚本](../../../platforms/beken/tools/build.sh)的数组顺序提取 27 个补丁，核对目录全集并逐个应用。共享工程构建时另按[原生入口](../../../firmware/beken/app/tools/build.sh)应用网络和麦克风的 3 项补丁。Dockerfile 在应用补丁前检查平台脚本和补丁清单的 SHA-256。经审核的输入变化后，在仓库根目录用下列命令复算清单摘要，更新 Dockerfile 中的固定值，并重建镜像。

```bash
(cd platforms/beken/tools && export LC_ALL=C && sha256sum build.sh patches/*.patch | sha256sum)
```

- [RV1106 配方](rv1106/Dockerfile)以普通用户从 Luckfox `824b817f889c2cbff1d48fcdb18ab494a68f69d1` 构建 Ultra eMMC Buildroot IPC，首次构建需为完整原厂 SDK 留出磁盘空间。最终镜像保留 GCC 8.3.0、ARMv7 uClibc 硬浮点 sysroot、媒体与 RGA 输出和 curl 许可。按[平台检查](../../../port/linux/rv1106/tools/setup_sdk.py)验证 SDK、板型和 ABI，下载并校验 `rockchip-rv1103-linux` 2.3.0。构建 USB 包仍会获取 LVGL、音视频与唤醒依赖，沿用[幸狐指南](../../../docs/boards/luckfox-pico-ultra-w/README.md)的原厂库摘要要求。

## 构建、推送与启用

从仓库根目录运行。脚本发现已暂存、未暂存或未跟踪的改动时会停止。省略 `--push` 时只构建并加载到本地。先在组织确认两个包均为私有、仅授权维护者及本仓库 Actions 可读，再使用具备写包权限的账户在本机登录 `docker login ghcr.io`。登录凭据不进入镜像或仓库。

```bash
bash tools/firmware/containers/build.sh bk7258 --push
bash tools/firmware/containers/build.sh rv1106 --push
```

脚本从 Buildx 元数据提取推送摘要，用 `docker buildx imagetools inspect` 回查，最后打印应填写的变量。按下表在仓库 Actions Variables 中配置。仅使用纯摘要引用。

| 变量 | 值 |
| --- | --- |
| `XIAOTAI_BK7258_BUILDER_IMAGE` | `ghcr.io/tangeai/xiaotai-bk7258-builder@sha256:<64 位小写十六进制>` |
| `XIAOTAI_RV1106_BUILDER_IMAGE` | `ghcr.io/tangeai/xiaotai-rv1106-builder@sha256:<64 位小写十六进制>` |
| `XIAOTAI_SYMBOLS_AGE_RECIPIENT` | 维护者离线运行 `age-keygen -o identity.txt` 生成的 `age1…` 公钥。私钥保存在仓库外，禁止上传 |

优先在两个私有包中给本仓库 Actions 授予读权限，使用自动签发的 GitHub 令牌，无需新增 Secret。需要独立凭据时只配置拥有相应包只读权限的 `GHCR_PULL_TOKEN`。发布任务单独申请内容写权限。不要在仓库配置写包令牌。

## 验收与取回

确保默认分支上已登记[发布工作流](../../../.github/workflows/release-firmware.yml)后，选择可信的目标提交进行手动干跑，版本用 `X.Y.Z` 或 `X.Y.Z-rc.N`。保留 `dry_run=true`，核对全部板卡、验包摘要和 12 件公开资产。缺任一构建镜像将使对应任务及汇总失败。关闭干跑或推送同提交的附注版本标签时只创建或更新草稿。重新运行会刷新草稿说明与附件，请先保存人工编辑。正式发布前按[发布政策](../../../docs/development/release-policy.md)核对附注标签、双语说明、第三方许可、下载哈希与逐板实测。

公开仓库的 Actions 附件可被读取。每板符号包在上传前使用 age 加密，汇总密文保留 90 天。下载 `verified-symbols` 后在可信主机的空目录执行 `age -d -i "$IDENTITY" "$BOARD.tar.gz.age" | tar -xz`。禁止将私钥、解密后的文件或完整构建日志放入 Release。
