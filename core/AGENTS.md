# core/ · ② 业务

先读根目录 [AGENTS.md](../AGENTS.md) 与 [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) 第 5.2、5.5、6 节。检查用 [layer-l2-core](../skills/layer-l2-core/SKILL.md)。

过渡期内 `core/media/` 承载 ④b 媒体处理，仍须遵守「TiRTC 只传输、媒体处理留在端侧管线」。

## 可做

- 用原生 C 维护 AI、通话、对讲、查看、录音、配网、OTA 等状态机。
- 向界面契约注册动作与状态快照；向 ③ 申请与归还资源租约。
- 通过 ④a 云服务接口与 ④b 媒体控制口执行业务。

## 不可做

- 不引入 C++。不出现芯片名、器件型号或原厂 SDK。
- 不直接调用底层 HTTP/MQTT 客户端，不拼接 URL 或 MQTT Topic。
- 不 `#include` TiRTC 头，不操作 ⑤–⑦ 硬件接口。
- 不在回调线程改业务状态；会话期间不直接写闪存。

## 本层接口

- 业务公开头与状态快照。
- ③ 仲裁、④a 云服务、④b 媒体控制口、公共基础、⑦ 系统/时钟基础契约。

## 验证

- 主机测试覆盖状态转移、代次过滤、来电与资源租约。
- 运行 `bash tools/check.sh` 与 `python3 tools/check_3_0_boundaries.py`。
- 通话、AI、对讲等实板行为未测时记「待实板验证」。
