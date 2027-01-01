# 立创·实战派BK7258

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/lckfb-bk7258/README.md)。按 `lckfb-bk7258` 选包，重启后核对 `3.0.0`（build 1000）。先备份 RF 校准和工厂数据，用 BKFIL 从 `0x0` 写入本板整包，禁止整片擦除。

[中文详页](../../../docs/boards/lckfb-bk7258/README.md) · [English guide](../../../docs/boards/lckfb-bk7258/README.en.md) · 固件版本与验证范围以详页为准。

[立创实战派 BK7258 实物图](../../../docs/images/boards/lckfb-bk7258.webp)只供辨认型号。照片与[启动探针报告](../../../docs/boards/lckfb-bk7258/probe-report.hardware.json)是否对应同一 PCB（印刷电路板）版本尚未确认，请对照实物丝印。

完整的环境、构建、烧录和验证步骤见
[板卡使用说明](../../../docs/boards/lckfb-bk7258/README.md)。本页只记录板级清单职责。

## 构建与烧录

    python3 tools/build.py --board lckfb-bk7258 --product products/companion/product.json

使用厂商 BK7258 下载工具将
`firmware/beken/app/build/lckfb-bk7258/companion/default/out/all-app.bin`
从 `0x00000000` 完整烧录，并保留 RF 校准和工厂数据分区。`app_pack.rbl` 仅用于
OTA（在线升级）。环境准备和工具限制见[共享工程说明](../../../firmware/beken/app/README.md)。

本板已升级为 schema v2 声明式板表，构建入口为共享工程 `firmware/beken/app`。
按键、音频功放、摄像头、显示与触摸引脚统一在 `board.json` 中声明，构建时由
`tools/generate_3_0_config.py` 自动生成板表与配置头，不再维护按板手写 `.c`/`.h` 文件。

当前工程内存图声明 8 MiB Flash、16 MiB PSRAM 和 640 KiB SRAM；2.x 回归对照基线保留为
`2.1.6 / 127`。启动日志中约 10.6 MiB 的 PSRAM 数值是 AP 动态堆，不是物理容量；
Flash JEDEC ID 仍待实板探针补齐。证据等级和分区明细见
[板卡使用说明](../../../docs/boards/lckfb-bk7258/README.md)及
[Flash 预算](../../../docs/boards/lckfb-bk7258/FLASH_BUDGET.md)。

## 历史记录

[历史候选版 rc.4 发布记录](https://github.com/tangeai/xiaotai/releases/tag/v3.0.0-rc.4)列出双核固件的编译与主机验包结果。该镜像待实板验证。
