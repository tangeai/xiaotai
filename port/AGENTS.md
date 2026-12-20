# port/ · ⑦ 统一芯片接口与移植

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.8、6 节。检查用 [layer-l5-port](../skills/layer-l5-port/SKILL.md)。接入新芯片另读 [port-new-chip](../skills/port-new-chip/SKILL.md)。

## 可做

- 维护按能力拆分的可选统一芯片接口：系统、网络、存储、OTA、总线、音频 PCM、屏刷新、摄像头、硬编解码、休眠。
- 在 `port/<平台>/` 实现本芯片具备的接口，并提供一致性测试。
- 公开头使用不透明对象，不含原厂类型。

## 不可做

- 不反向依赖 ①–⑥ 或 `common/`。
- 不在移植实现里写产品 UI、业务编排或媒体流控。
- 不自造原厂已提供的调度器或分配器。
- 不把编译通过写成实板通过。

## 本层接口

- `port/include/` 公开头与 [`port/contract.json`](contract.json)。
- 网络两件（HTTP、MQTT）只供给 ④a。

## 验证

- `python3 tools/check_port_contract.py`。
- 主机一致性测试与 Cortex-M33 探针。
- 目标芯片构建记「已编译」；未上板记「待实板验证」。
