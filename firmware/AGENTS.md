# firmware/ · ⑦ 原厂工程

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.8、6 节。检查用 [layer-l6-chip](../skills/layer-l6-chip/SKILL.md)。

板级工程若另有 `AGENTS.md`，在不违反本文件与根规则的前提下补充该板要求。

## 可做

- 保留最小启动入口、生成板表挂载、分区与芯片工程配置。
- 锁定 SDK 与工具链版本；原厂修补以登记过的补丁文件提交。
- ESP-IDF 与 Beken 保持各自独立工程。

## 不可做

- 不在原厂工程中编写产品 UI、业务编排或媒体流控。
- 不提交改过的原厂 SDK 源码副本、本机工具链、构建目录、密钥或无线网络凭证。
- 不把不同芯片平台的原厂工程合并成一个。
- 不把编译通过写成实板通过。

## 本层接口

- 目标板 `board.json` 声明的 SDK 版本与原生构建入口。
- 统一构建分发使用 `python3 tools/build.py`。

## 验证

- 目标工程完整构建记「已编译」。
- 分区或升级形态改动须附核对记录。
- 未完成实板烧录与功能步骤时记「待实板验证」。
