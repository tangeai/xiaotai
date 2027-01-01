# 觅感 BK7258

[v3.0.0 正式版下载与 SHA-256](../../../docs/downloads.md#sha-256) · [安装指南](../../../docs/boards/mgkfb-bk7258/README.md)。按 `mgkfb-bk7258` 选包，重启后核对 `3.0.0`（build 1000）。先备份 RF 校准和工厂数据，用 BKFIL 从 `0x0` 写入本板整包，禁止整片擦除。

[中文详页](../../../docs/boards/mgkfb-bk7258/README.md) · [English guide](../../../docs/boards/mgkfb-bk7258/README.en.md) · 固件版本与验证范围以详页为准。

本板已迁入 3.0 共享工程 [`firmware/beken/app/`](../../../firmware/beken/app/)，
由 [`board.json`](board.json) 声明双 GC9D01 圆屏（逻辑画布 320×160、`count: 2`）、
实体按键（S1/S2/S3 与硬件复位 K1）、无触摸配置、GC2145 DVP 摄像头、音频功放（GPIO50）与共享供电（GPIO52），
不再维护按板手写 `.c`/`.h` 文件。

[开发板指南](../../../docs/boards/mgkfb-bk7258/README.md) ·
[硬件依据](../../../docs/boards/mgkfb-bk7258/hardware-ir.json) ·
[BK7258 平台决策 ADR 0003](../../../docs/adr/0003-beken-bk7258-platform.md)

## 构建入口

```bash
python3 tools/build.py --board mgkfb-bk7258 --product products/companion/product.json
```

GPIO、器件依据与实板验证状态见开发板指南与硬件记录；2.x 回归对照基线保留为 `2.1.6 / 71`。
