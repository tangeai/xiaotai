# app/ · ① 界面与交互

本目录承载视觉与非视觉呈现、输入到已注册业务动作的映射，以及界面生命周期。权威业务状态在 `core/`。

先读：[app/AGENTS.md](AGENTS.md) · [PRD v2.1 第 5.1 节](../docs/framework/architecture/prd-framework-architecture.md) · 检查：[layer-l1-app](../skills/layer-l1-app/SKILL.md)、[product-ui](../skills/product-ui/SKILL.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `ui_core/` | 共享界面渲染基础 |
| `companion_ui/` | 小钛共享页面与终端适配。[联系人页](companion_ui/src/companion_contacts.c)通过[界面契约](../common/framework/include/xiaotai/ui_contract.h)读取快照、提交动作 |
| `ui_themes/` | 主题、显示组件和字体等资源 |
| `lua_ui/` | Lua 界面运行环境 |
| `headless_key/` | 无屏设备的单键手势识别与动作映射 |
| `desk_console/` | 桌面样例的文本前端与开机自测；`assembly/desk_app.c` 是 Linux 与 Windows 样例共用的命令行应用 |
| `status_panel/` | 桌面样例实时状态的屏上文字条 |
