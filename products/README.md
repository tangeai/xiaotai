# 产品清单

每个产品只维护一份 `products/<id>/product.json`，不因设备、平台或资源级别不同而复制，也不得出现芯片名、开发板型号或器件型号。各参考产品在开源框架下地位平等，通过各自清单与交互规约独立选择产品策略。现有正式参考产品：

- [小钛（`companion`）](companion/product.json)（[交互规约](companion/INTERACTION_SPEC.md)）：官方默认参考产品，以 AI 语音对话与通话为必需功能，支持微信通话与多人对讲，实时查看与视频通话按摄像头能力选配；默认采用完整触摸大屏布局并启用语音控制。
- [门铃（`doorbell`）](doorbell/product.json)：首页为门铃，以通话为必需功能，微信通话、AI 对话、多人对讲、实时查看与视频通话按能力选配；默认采用完整触摸紧凑布局并启用语音控制。

清单描述应用、首页、必需与可选功能、交互偏好、仲裁策略和插件。生成器从另行提供的板卡硬件清单取得级别和客观硬件能力。必需项缺失时停止；不支持的可选项自动裁剪，不写回产品。最低资源级别不带插件。

产品的交互与显示严格遵循 **4 + 1 独立维度解耦模型**：硬件层（`board.json`）只声明屏幕数量与几何、`full_ui_capable`、`touch` 与物理按键集合（未定义即无响应）；产品层（`product.json`）独立声明屏上显示什么（完整 UI 交互界面、状态字幕、双眼表情或自定义画面）、策略开关、按键映射与语音意图白名单，且 `full_ui_capable: false` 的小屏不允许强制启用完整交互 UI。过渡期交互形态收敛为 `touch-full`、`display-key`、`headless-key` 三档，双眼动画仅作为 UI 层显示内容选择，不再单独定义为交互档名或产品名。框架级通用交互机制、安全默认值原则与可配置策略维度详见[开源框架多形态交互机制与配置指南](../docs/product/PRODUCT_INTERACTION_PROFILES.md)；官方参考产品「小钛」的具体业务交互规约详见 [`companion/INTERACTION_SPEC.md`](companion/INTERACTION_SPEC.md)。当前 `products/*/product.json` 执行 `schema_version: 2` 校验规则，更多产品策略字段随清单版本演进逐步启用。

修改后运行 `python3 tools/generate_3_0_config.py --all`，再运行 `python3 tools/generate_3_0_config.py --all --check` 和 `python3 tools/check_3_0_boundaries.py`。详见 [PRD v2.1 第 8 节](../docs/framework/architecture/prd-framework-architecture.md) 与 [product-ui](../skills/product-ui/SKILL.md)。
