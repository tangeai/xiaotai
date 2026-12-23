# 百里 BR28 / ACE86S 的 SDK 补丁

开发者自行注册百里账号，取得官方 SDK 和 ByleStudio 工具链。仓库保存针对
[byle-sdk.pin](byle-sdk.pin) 的补丁、检查工具和构建入口。不要提交整个 SDK、
本机账号配置、生成的库、固件或 SDK 内的 `xiaotai_app` 目录联接。

## ACE86S 构建方式

默认使用正式配置和仓库内的预编译库 `libTiRTC.a`。日常编译无需同级 TiRTC
源码。构建工具核对 [固定版本](tirtc.release.pin) 和[二进制清单](BINARIES.md)，
直接链接云端 Release 包中的静态库。更换库时参阅[升级步骤](TIRTC-UPGRADE.md)。
原厂 SDK、下载账号、完整 KWS 交付包、密钥和本机工作区不随代码分发。

## 从官方源码构建

验证环境为 Windows、Git Bash、Python 3.11+ 和百里 pi32v2 工具链。
工作目录使用无空格的 ASCII 路径。在包含 `xiaotai/` 的父目录打开 Git Bash。
将 ByleStudio 的 pi32 工具链放在同级的 `toolchains/pi32/`，或提前设置
`BYLE_PI32_DIR` 指向安装目录。下面的 SDK 路径必须专用于本次构建。SDK 打包脚本会清理其 `output/` 文件。

```bash
set -e
git clone -c core.autocrlf=false https://git.byle-account.cn/byle/byle_ai_audio_ui_sdk.git byle-sdk
git -C byle-sdk checkout --detach e7d78bb0431444f1da1151e53ecac5590b4d6460
export BYLE_SDK_DIR="$(cygpath -m "$PWD/byle-sdk")"
export BYLE_PI32_DIR="${BYLE_PI32_DIR:-$PWD/toolchains/pi32}"
cd xiaotai
python third_party/tools/apply_byle_patches.py --sdk "$BYLE_SDK_DIR" --check
python third_party/tools/apply_byle_patches.py --sdk "$BYLE_SDK_DIR"
python third_party/tools/check_byle_patches.py --sdk "$BYLE_SDK_DIR"
# 后续构建自动安装“小钛小钛”。请先确认下文所列的 KWS 授权范围。
export PATH="$(cygpath -u "$BYLE_PI32_DIR")/bin:$PATH"
python -B tools/build.py --board ace86s-baseboard-v3
```

首次应用到干净 SDK 应更新 25 个文件，重复执行更新 0 个。预检不会写 SDK。检查工具
要求 SDK 根目录和 HEAD 正确，逐文件核对完整内容，允许 LF/CRLF 差异。
它在临时目录重放全部补丁并核对输出，再写入需要更新的文件。遇到旧补丁、
手工修改或错误基线，保留现场，换干净 SDK 重试。检查范围限于补丁覆盖的
文件，另有库哈希与 IR 校验。请勿在原厂 IDE 中重新生成板级配置后直接打包。

构建入口检查目录联接，生成 KWS 资源、板级头文件、库副本、文件列表和打包
脚本，调用官方 make 和链接器。成功时显示 `Link complete`，输出
`$BYLE_SDK_DIR/byletools/out.bin`。换配置时使用新的 SDK 构建目录，避免
make 复用旧宏对应的对象。构建号由本地计数器产生，首次为 1。用 `BYLE_PROFILE` 选择构建配置。显式 `--release` 优先于继承的诊断环境变量。
公共验证包工具默认跳过本板，生成 `.fw` 请按下方单独离线打包步骤操作。
默认 `release` 关闭音频黑匣子、内存和建连统计。需要排查时，在另一份
已打补丁的 SDK 上执行 `BYLE_PROFILE=diagnostic python -B tools/build.py --board ace86s-baseboard-v3`。
两者使用相同的音频、网络及音量控制策略。不要并行复用同一份 xiaotai 检出目录或 SDK。
直接运行 `bash third_party/tools/build_offline.sh` 进入同一流程。Windows 下请确保
`where.exe bash` 的首项为 Git Bash，避免 Python 调起 WSL。
生成的链接回执和本地计数器不属于补丁。

### 单独离线打包

先断开 BR28 和下载器，确认 SDK 的 `output/` 无需保留。沿用上面的 Git Bash
环境，仅在本轮链接成功后执行。工具会枚举 PnP、磁盘和串口，检查失败时停止。

```bash
post="$(cygpath -m "$PWD/firmware/byle/br28/ace86s-xiaotai/tools/kernel_trace_safe_post.py")"
(
  cd "$BYLE_SDK_DIR"
  python "$post" --offline-package out.bin
  test -s byletools/flash.fw
  cmp byletools/flash.fw output/ace86s-xiaotai-boot-diag.fw
  sha256sum byletools/flash.fw
)
```

检查打包日志中的 VM 范围 `0x2c9000..0x3f9000` 和镜像大小。打包完成不代表
已烧录或验证通话。请保留本次固件哈希、构建配置和板级目录的
`build/progress141-link-receipt.json`。提交标识和构建时间会影响镜像哈希。

## 默认唤醒词“小钛小钛”

正式版和诊断版都会在 SDK 的 `pre_build` 前自动安装[小钛唤醒段](../platforms/byle/kws/xiaotai-wake/wake_section.bin)。
首次构建请使用上面指定版本的干净 SDK 副本，无需另外下载唤醒包或手动修改头文件。

[安装脚本](tools/install_byle_wake.py)校验 KWS 6.1、grammar 3.2、XL 模型、
SDK 映射头和授权类型。504 字节的资源来自小钛工程，构建时保留 SDK 的 12 字节
文件头和偏移 `0x1f8` 起的命令段，仅替换中间的唤醒语法，同步唤醒表、名称和
`2097082204U` 映射。链接后检查 `out.bin` 是否包含完整的目标语法，失败时停止构建。

维护者已确认这份唤醒语法可以随小钛项目公开分发，详见[第三方资产清单](../THIRD_PARTY.md)。
设备仍需匹配的百里 KWS 授权。脚本无法验证实际设备授权，也不会替换 SDK 密钥或声学模型。
使用其他授权时，请用对应产品的 ByleStudio 工程重新生成匹配的资源和映射。
单独分发语法、跨产品使用或分发完整固件前，请另行核对授权范围。

## 补丁维护

[series](patches/series) 决定顺序。每个 SDK 文件只归属一个补丁。仓库中的
`*.patch.in` 是补丁模板，请使用上面的安装命令，不能直接交给 `git apply`。
模板保留目标路径、修改前后的 Git blob 校验值和修改行的位置。安装工具只从开发者
本机固定版本的 SDK 读取原文，在临时目录生成结果。全部文件校验通过后才写入。

模板采用零上下文的行号范围 `@@ -起点,行数 +起点,行数 @@`，删除的原文不随模板保存。
`+` 表示新增行。`@copy 起点:终点` 从同一原文件按行取内容（从 1 开始，含两端），
可选的第三个参数表示去掉行首尾空白后重新缩进的空格数。
缩进参数后加 `keep-trailing` 时保留原行尾空白，以匹配已验证的内容哈希。
KWS 交接复用本地 SDK 的清理流程，打包模板只保留原入口头文件及自有的离线输出逻辑。

| 编号 | 责任范围 |
|---|---|
| 0001 | 麦克风、DAC 参考、ansA 和音频内存统计 |
| 0002 | KWS 采集交接 |
| 0003 | 官方 AEC 参数和初始化检查 |
| 0004 | 蓝牙配置 |
| 0005 | MAC 回退 |
| 0006 | 构建入口、板级配置、应用目录、BLE 和 WiFi 接入 |
| 0007 | 离线打包、VM 边界和输出文件名 |
| 0008 | 堆日志和 CPU 诊断 |
| 0009 | 统一调度网络提示与验证码，由小钛网络适配层处理 DNS 配置 |
