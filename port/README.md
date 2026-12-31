# port/ · ⑦ 统一芯片接口与移植

本目录提供按能力拆分的可选统一芯片接口，以及主机与各系统的移植实现。公开头使用不透明对象，不含原厂类型。原厂工程在 `firmware/`。

先读：[port/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.8 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l5-port](../skills/layer-l5-port/SKILL.md)。接入新芯片另读 [port-new-chip](../skills/port-new-chip/SKILL.md) 与 [porting-new-chip.md](../docs/framework/porting-new-chip.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `include/` | 公开头 |
| `common/` | 各端口共用实现 |
| `host/` | POSIX 主机实现 |
| `win32/` | Windows 最小差额 |
| `esp-idf/` | ESP-IDF 实现 |
| [beken/](beken/README.md) | BK7258 共享工程的 AP/CP 移植与主机模拟测试 |
| [linux/](linux/README.md) | 嵌入式 Linux 系统实现，桌面模拟仍使用 `host/` |
| [byle/](byle/README.md) | 百里 JL701N / BR28 工具链、头文件和补丁验证，尚未注册板卡 |
| `contract.json` | 移植契约 |
| `tests/` | 不依赖原厂 SDK 的端口测试 |
