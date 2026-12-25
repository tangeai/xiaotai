# 立创·实战派BK7258

> 板卡照片和准确的 PCB（印刷电路板）版本待补；当前身份必须结合实物丝印和启动探针报告核对。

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

3.0 共享工程固件已通过双核交叉编译验证；硬件行为以当前固件的实板验证结果为准，
不能用旧探针报告或编译通过替代实板验证。
