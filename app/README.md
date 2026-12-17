# app/ · L1 应用层（含呈现与交互）

先读：[边界文档](../docs/architecture/01-L1应用层边界.md) · 检查：[layer-l1-app](../skills/layer-l1-app/SKILL.md) · [分层协作框架](../docs/framework/分层目录与Agent-Skill协作框架.md)

| 项 | 内容 |
|---|---|
| 放什么 | 原生 C 应用与页面；按键、触摸、语音交互；交互降级；`plugins/` 放可选脚本插件（Lua 等，渲染依赖 LVGL）。 |
| 不放什么 | 网络协议调用、硬件操作、业务状态、板名与芯片名分支。 |
| 可以依赖 | L2 核心业务层的公开接口、LVGL、公共能力。 |
| 2.x 迁移来源 | `product/interaction/`、`product/lua_apps/`、`product/script_apps/`、`product/python_apps/`、`product/assets/`，以及 `product/src/` 中的界面视图、表情动画和脚本宿主。 |
| 修改权限 | 开放层：一名维护人审核 + 检查 Skill 通过。 |

本目录是 3.0 的目标位置。2.x 代码按层用轻 PR 逐步迁入，每次只搬一块、行为不变。

## 现状

| 目录 | 内容 |
|---|---|
| `desk_console/` | 桌面样例的文本前端与开机自测（`xiaotai/desk_console.h`）：一行一条命令，固定 10 步脚本；桌面样例报的网络连上、断开也从这里打印。主机测试 `desk_selftest`。 |

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
