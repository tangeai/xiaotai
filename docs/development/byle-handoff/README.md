# 小钛 × 百里 ACE86S 适配交接

本目录是给后续工程师/模型的完整交接材料。代码在分支
`feat/byle-ace86s-port`；拉取仓库即可看到全部文档、源码和构建脚本。
固件可自行编译，SDK 与机器路径按你方环境处理，本文只记录约束与已验证事实。

## 阅读顺序

1. [基线](../byle-baseline.md) — 首版固件做了什么、验证到哪、已知限制。
2. [实现计划](IMPLEMENTATION-PLAN.md) — 目标、决策、阶段、接口、预算。
3. [代码地图](CODE-MAP.md) — 分层、数据流、文件职责、改哪里。
4. [过程记录](PROCESS-LOG.md) — 实际实施顺序、遇到的错误与修复方式。
5. [剩余工作](REMAINING-WORK.md) — 按优先级列出的 TODO 与验收标准。
6. [SDK 集成约束](SDK-INTEGRATION.md) — 哪些是硬约束、哪些随 SDK 版本变化。
7. [网络适配调研](../byle-lwip-network-port.md) — 杰理 lwIP 的语义差异与规则。
8. [适配计划稿](../byle-br28-port-plan.md) — 更早的计划稿（历史上下文）。
9. [开工档案](../byle-port-handoff.md) — 上一会话的现场记录（历史上下文）。

板卡使用说明：[ace86s-baseboard-v3](../../boards/ace86s-baseboard-v3/README.md)。
平台说明：[platforms/byle](../../../platforms/byle/README.md)。

## 一句话状态

全量 xiaotai（AI/呼叫/微信/H5 音频/房间/绑定/联系人）已编入 BR28 固件并通过
clean 重建；BLE 配网、TiRTC、KWS 唤醒已接入。AEC 为直通桥接，按键/LED GPIO、
console 命令、RSSI/heap 指标仍是 TODO；实板行为待烧录验证。

## 关键事实

| 项 | 值 |
|---|---|
| 平台 / 目标 | `byle` / `br28` |
| 板卡 ID | `ace86s-baseboard-v3` |
| 固件入口 | `firmware/byle/br28/ace86s-xiaotai/tools/build.sh` |
| 首版固件 | `ace86s-xiaotai-0.1.0.fw`，2,651,872 B |
| SHA-256 | `70e8ff9edb6aaae2f6c7f3bce46013e97d28208791f854aff7c40f108f6f1ccf` |
| 双 bank 代码 | 2696 K / 2712 K（余量约 108 KB） |
| 构建可复现 | 首版 `make clean` 重建哈希一致；配网修正后的当前版本尚未重做 clean 复现 |
| 我方 Byle SDK 基线 | `e7d78bb`（你方可用更新版本，见 SDK 集成约束） |

## 边界

- 视频、屏幕、触摸不做（硬件不存在）。
- 不使用百里云端 AI、TTS、UI、手机 App 业务；KWS 只作唤醒源。
- 服务端不改；绑定页与 `/services` 协议沿用 xiaotai 现有实现。
- 配网走 BLE，不走 SoftAP 门户（SDK 的 AP/扫描是空桩）。
