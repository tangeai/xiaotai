# 百里 ACE86S Module + Baseboard V3

开发板目录 · [中文](../../../docs/boards/README.md) · [English](../../../docs/boards/README.en.md)

[板表](board.json) 描述 JL701N（BR28）的无屏接法，状态为 `bring-up`。
唯一变体 `default` 使用[共享诊断工程](../../../firmware/byle/app/README.md)。
[同内容的测试样本](board.sample.json) 供独立 HAL 主机测试读取，构建工具只登记 `board.json`。

因不同版次的引脚不兼容，目录名和板卡 ID 按[板卡命名规则](../../../docs/boards/README.md)保留 `-v3` 后缀。

## 复核方法

在仓库根目录使用 Python 3 和 `jsonschema >= 4.10` 运行以下命令。

```sh
python3 tools/build.py --validate-only boards/byle/ace86s-baseboard-v3/board.json --json
python3 tools/tests/test_byle_ace86s.py
python3 tools/build.py --list-boards
python3 tools/build.py --board ace86s-baseboard-v3 --product voice-companion --dry-run
python3 tools/generate_3_0_config.py --all --check
```

单文件校验成功时返回空数组 `[]`。测试还会在临时目录中按 `boards/byle/ace86s-baseboard-v3/board.json`
复核同一份内容，检查错误引脚、极性和平台组合的 JSON 诊断。构建预览应显示百里原生入口 `firmware/byle/app/link.py`，只打印命令，不调用工具链。

## 硬件依据与验证范围

[硬件证据](hardware-ir.json) 按来源标识、文件路径和行号记录依据。
`build31` 指向[历史板级指南](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/docs/boards/ace86s-baseboard-v3/README.md)所在提交。
`sdk` 指向[版本清单](../../../third_party/byle-sdk.pin)锁定的百里 AI Audio UI SDK
`e7d78bb0431444f1da1151e53ecac5590b4d6460`。

| 项目 | 依据与限制 |
|---|---|
| 输入 | PB1 是启动下载键，运行时映射为同一枚主键。输入上拉、低电平有效。**上电或复位时请松开 PB1**，以免进入下载模式。引脚复用、原厂扫描器是否释放该脚及采样时延待实板验证。 |
| 音频 | 历史实现使用片内 ADC 单麦采集、DAC 播放和 DAC 内部回读作为回声参考。板表声明硬件路径，未验证当前固件的采播或回声消除效果。 |
| 网络 | 历史接法使用 BK7238 和 UART。具体引脚及总线占用待实板确认。 |
| 显示与成像 | 此配置无屏、无触摸、无相机。未核验其他底板版本或扩展接法。 |
| 存储与分级 | SDK 的 `0x400000` 是配置值。旧指南记载无外接 PSRAM。未独立核实实物容量，两项均填 `null`。不从 VM 地址推断容量、保留脚或可擦写区域。`T1` 沿用 [BR28 草稿](../../schema/README.md)的校验分级，实际资源余量待测。 |

板表校验不启动硬件。有关 GPIO 访问范围和 SDK 环境，请参阅[百里端口说明](../../../port/byle/README.md)。

## 回声参考与回声消除

板表中的 `aec` 是板级能力声明，`aec_reference` 表示 DAC 回读路径。

[历史采集代码](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/platforms/byle/src/xiaotai_ans194.inc#L281-L389)
将 16 kHz 单麦和参考各 256 点交给独占的原厂 SSP 任务。旧工程与唤醒通路共享算法实例。

[历史构建配置](https://github.com/tangeai/xiaotai/blob/1b5d8cefb90e9c3064be84edc9a9bdaea62d8fb5/third_party/patches/0006-build-system.patch.in#L209-L216)
使用 SDK 的 `ACE86SV02` 板型宏。宏名不能用来推断实物底板版次。

在 3.0 中，只有显式启用 PCM 并通过板级准入的装配才会提供采播部件。
[百里端口](../../../port/byle/README.md)从 DAC 获取回声参考，回读不完整时舍弃整对采样。
参考可用时仍需单独查询[回声消除接口](../../../hal/include/xiaotai/hal_audio_aec.h)。
当前百里装配未提供算法后端，初始化后查询或打开 16 kHz、16 位 AEC 均返回 `XIAOTAI_ERR_NOT_SUPPORTED`。

运行 `python3 tools/run_3_0_host_tests.py -R '^hal_byle_audio_reference48$'` 可用独立模拟的
48 kHz DAC 回读信号检查参考采样位置和跨块连续性。物理时延、双讲效果及运行内存仍待实板验证。
