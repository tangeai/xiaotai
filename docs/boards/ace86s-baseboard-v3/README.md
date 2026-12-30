# 百里 ACE86S Module + Baseboard V3

板卡 ID 为 `ace86s-baseboard-v3`。当前 3.0 支持板表校验、产品配置生成和最小启动工程的构建预览。整机功能待实板验证。

## 烧录

当前没有可供烧录的 3.0 固件包。请勿将诊断用的 `boot.elf` 写入设备。
验证固件工具会拒绝为此板生成镜像。旧版升级过程可能擦除 VM，启动时原厂代码也可能整理或重置存储区。
在确认分区、擦除范围及用户数据备份恢复能力前，请保留设备原状。

## 首次使用

核对底板丝印为 V3。不同版次的引脚不兼容。上电或复位时松开 PB1，避免进入下载模式。
主机检查无需接入设备。诊断入口不会启动配网或应用会话。

## 规格

| 项目 | 板级配置 |
|---|---|
| 芯片 | JL701N（BR28），pi32v2-r3 |
| 输入 | 一枚 PB1 主键，低电平有效，内部上拉 |
| 网络 | BK7238 模组，通过 UART 连接 |
| 显示与成像 | 无显示屏、触摸和相机 |
| 存储 | Flash 和 PSRAM 实物容量均未确认，板表保留空值 |

## 音视频参数

单麦经片内 ADC 采集，DAC 播放并提供内部回声参考。参考信号可用性与回声消除算法需分别验证。
当前诊断入口没有启动音频。无视频采集和显示。

## 环境与依赖

主机检查需要 Python 3、Git 和 `jsonschema>=4.10,<5`。离线交叉链接另需 Windows x64、
Python 3.12、ByleStudio 1.1.15 和[固定版本的原厂 SDK](../../../third_party/byle-sdk.pin)。
请按[百里端口说明](../../../port/byle/README.md)获取工具链与 SDK、校验 SHA-256 并设置本地路径。

## 原理图与硬件资料

[硬件记录](../../../boards/byle/ace86s-baseboard-v3/hardware-ir.json)列出已核对的来源。
[板级说明](../../../boards/byle/ace86s-baseboard-v3/README.md)区分已知接法和待核实的硬件事实。
复用其他底板前请核对对应版次的原理图。

## 开发

[板表](../../../boards/byle/ace86s-baseboard-v3/board.json)声明硬件。
默认产品 [voice-companion](../../../products/voice-companion/product.json) 选择无屏单键、AI 对讲和微信语音通话。
请在仓库根目录执行以下命令查看实际分发路径。

```sh
python3 -B tools/build.py --board ace86s-baseboard-v3 --product voice-companion --dry-run
```

预览应显示 `firmware/byle/app/link.py`。不需要连接下载口或日志口。

## 编译

可单独生成配置，检查 `xiaotai_product_config.h` 和 `xiaotai_sdk_managed.h`。

```sh
python3 -B tools/generate_3_0_config.py --board boards/byle/ace86s-baseboard-v3/board.json --product products/voice-companion/product.json --out build/ace86s-config
```

交叉链接步骤见[最小启动工程](../../../firmware/byle/app/README.md)。诊断链接会在独立暂存目录重新生成配置，使用新的输出目录，避免复用旧结果。

## 测试

```sh
python3 -B tools/build.py --validate
python3 -B tools/generate_3_0_config.py --all --check
python3 -B tools/tests/test_byle_ace86s.py
python3 -B tools/tests/test_generate_3_0_config.py ByleGenerationTests
```

最后一条命令需要带 `cc` 的 Linux 主机环境。它会检查生成板表的 C 语法和启动入口的宏展开。

## 排查

- 找不到板卡时，运行 `python3 -B tools/build.py --list-boards`，核对完整 ID 和仓库分支。
- 提示缺少 SDK 时，先用 `--dry-run` 核对命令。交叉链接需要 `BYLE_SDK_DIR` 和 `BYLE_PI32_DIR`。
- 提示输出目录已存在时，请为诊断链接指定一个新的 `--out` 路径，保留原有产物。

## 验证状态与已知限制

**主机或 CI 已验证**的范围为板表、配置生成与构建分发。**待实板验证**的范围包括实际启动、存储保护、
蓝牙配网、Wi-Fi 回连、单键、语音唤醒、音频采播、回声消除、通话和运行时资源余量。
旧固件的实板记录不能证明当前 3.0 工程具备这些能力。
