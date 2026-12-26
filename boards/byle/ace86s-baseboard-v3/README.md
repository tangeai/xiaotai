# 百里 ACE86S Module + Baseboard V3

[板表样本](board.sample.json) 描述 JL701N（BR28）的无屏接法，供 Schema v2 单文件校验使用。
样本使用 `bring-up` 状态、单个 `default` 变体和共享工程根 `firmware/byle/app`。
构建工具会扫描 `boards/*/*/board.json`，包括 `bring-up` 板卡。请保留样本文件名，避免将未装配的工程加入构建清单。

因不同版次的引脚不兼容，目录名和板卡 ID 按[板卡命名规则](../../../docs/boards/README.md)保留 `-v3` 后缀。

## 复核方法

在仓库根目录使用 Python 3 和 `jsonschema >= 4.10` 运行以下命令。

```sh
python3 tools/build.py --validate-only boards/byle/ace86s-baseboard-v3/board.sample.json --json
python3 tools/tests/test_byle_ace86s.py
python3 tools/build.py --list-boards
```

单文件校验成功时返回空数组 `[]`。测试还会在临时目录中按 `boards/byle/ace86s-baseboard-v3/board.json`
复核同一份内容，检查错误引脚、极性和平台组合的 JSON 诊断。构建清单中应无该板 ID。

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
