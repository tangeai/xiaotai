# app/ · L1 应用层（含呈现与交互）

> **已被取代（2026-12-19）**：自 2026-12-19 起，xiaotai 架构以 [架构产品需求文档 v2.1](../docs/framework/architecture/prd-framework-architecture.md) 为唯一基准。本页按旧「六层架构」编写，仅供历史参考；与新文档冲突时以新文档为准。完整改写将在 P0 代码拆分时同步完成。

先读：[app/AGENTS.md](AGENTS.md) · [PRD v2.1](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l1-app](../skills/layer-l1-app/SKILL.md)。旧 [L1 边界文档](../docs/architecture/01-L1应用层边界.md) 仅供历史参考。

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
| `desk_console/` | 桌面样例的文本前端与开机自测（`xiaotai/desk_console.h`）：一行一条命令，`frame <JSON>` 把一条协议帧交给桌面样例（被拒时说“协议帧被拒（原因）”）；固定 20 步脚本由真实 JSON 帧驱动（AI 字幕帧：句中、带情绪的整句、整句；来电、拒接、接听、挂断信令帧：AI 播报字幕时来电转提醒、拒接 AI 照常、接听让 AI 交出音频，通话中 PCMA 8k 媒体回环 25/25 帧、挂断后媒体不通；畸形帧、未知情绪词被拒，设备档案帧）；桌面样例报的网络连上、断开也从这里打印。`key`、`touch X Y`、`status` 驱动并打印实时状态（`xiaotai/desk_status.h`）。信令命令（`core/bridge` 进程内）：`mqtt <JSON>` 像在线连接那样把一帧交给信令桥，`online` 报连接上线（桥发出设备档案），`contacts` 说联系人簿，`bridge` 打印桥的计数；`xiaotai_desk_console_publish` 是给桥的发送函数（打印 `[发布] <JSON>`），`xiaotai_desk_console_contacts()` 给桌面样例一本 4 个编造联系人的簿（2 个设备、2 个微信）。第二段固定脚本 11 步（`xiaotai_desk_console_signal_selftest()`）：联系人、上线发档案、设备联系人按号码来电被认出并由服务端接听、挂断（各发回执帧）、微信联系人来电被拒（回执带 `reason` user）、AI 整句带情绪、被拒帧只计数、桥计数。现场诊断：`xiaotai_desk_console_diag()` 配好 `common/at` 的只读诊断控制台后，以 `AT` 开头的行交给它；`AT+STATUS` 报网络、占音频的活动、通话与 AI 的状态和代次、联系人数，`AT+HAL` 报需求、具备、缺口掩码与开机自检就绪/失败的部件，全部来自实时状态快照，只读。主机测试 `desk_selftest`（含媒体步的帧数、0 丢帧、桥开关各 1 次、RMS 落在合成音 ±3%；信令脚本 11/11，档案带 `3.0.0` 与构建号 2；诊断各命令的输出契约与拒绝）。 |
| `status_panel/` | 把桌面样例的实时状态画成屏上的文字条（`xiaotai/status_panel.h`）：自带 5×7 点阵字体，按屏幕大小放大；标题栏右端可放一个按钮（`xiaotai_status_panel_set_button()`，换字只重画标题条，`xiaotai_status_panel_button_hit()` 判断触点）；放不下的小屏（128×64 单色 OLED）用精简排版：字形不放大、标题一格高、其余每行一个字形高，九行正好占满 64 行；填调用方给的条带缓冲，交给胶水接的 `present()` 送屏，不碰硬件、不用 LVGL。第一次画满屏，之后只重画内容变了的那几条；最后两条是 AI 状态（含情绪、被来电暂停）与最新一句字幕（非 ASCII 字符每个画成一个 `?`）。主机测试 `status_panel`。 |

**给本层 Agent**：开工前读上面的边界文档和检查 Skill；只改本目录及其测试；需要别层提供新接口时，按协作框架写跨层接口变更单，不直接改别层。
