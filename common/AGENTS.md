# common/ · 公共基础

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.3、5.9 节。仲裁规则另读 [guide-call-arbitration](../skills/guide-call-arbitration/SKILL.md)。

## 可做

- 事件总线与事件目录、能力表、异步配置存储、日志诊断、电源管理。
- ③ 资源仲裁在独立目录定型前，可继续放在 `common/framework/`，但只管理五类资源租约。

## 不可做

- 不反向依赖 ①–⑥，不写入具体业务语义。
- 不在实时路径打日志；通话或 AI 期间配置只暂存，空闲后再落盘。
- 仲裁服务不依赖具体业务、媒体、协议、外设或芯片 SDK。
- 抢占流程必须异步，不得在 UI 或调度线程忙等。

## 本层接口

- 公共公开头与事件目录条目。
- 仅依赖 ⑦ 系统/内存/时钟/KV/日志/休眠基础契约。

## 验证

- 主机测试覆盖事件顺序、存储落盘时机与租约回收。
- 运行 `bash tools/check.sh` 与 `python3 tools/check_3_0_boundaries.py`。
